#include "strata/db.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <exception>
#include <map>
#include <mutex>
#include <thread>

#include "entry.hpp"
#include "wal.hpp"

namespace strata {
namespace {

constexpr const char* kMarkerName = "STRATADB";

Status checkKey(Slice key) {
  if (key.empty()) return Status::invalidArgument("key must not be empty");
  if (key.size() > kMaxKeySize) return Status::invalidArgument("key too large");
  return Status::ok();
}

/// Runs `fn`, converting any exception (e.g. std::bad_alloc) into a Status so that
/// nothing propagates across the public API.
template <class F>
Status guarded(F&& fn) noexcept {
  try {
    return fn();
  } catch (const std::exception& e) {
    return Status::internal(e.what());
  } catch (...) {
    return Status::internal("unknown exception");
  }
}

std::string numberedName(const std::string& dir, std::uint64_t number, const char* ext) {
  char buf[40];
  std::snprintf(buf, sizeof buf, "%06llu.%s", static_cast<unsigned long long>(number), ext);
  return dir + "/" + buf;
}

bool parseNumbered(const std::string& name, const std::string& ext, std::uint64_t* number) {
  const std::string suffix = "." + ext;
  if (name.size() <= suffix.size() || name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) return false;
  std::uint64_t n = 0;
  for (std::size_t i = 0; i < name.size() - suffix.size(); ++i) {
    if (name[i] < '0' || name[i] > '9') return false;
    n = n * 10 + static_cast<std::uint64_t>(name[i] - '0');
  }
  *number = n;
  return true;
}

class DBImpl final : public DB {
 public:
  DBImpl(std::string path, Options opts, Env* env, std::unique_ptr<Env> owned_env)
      : path_(std::move(path)), opts_(opts), env_(env), owned_env_(std::move(owned_env)) {}

  ~DBImpl() override {
    {
      std::lock_guard<std::mutex> g(mu_);
      stop_ = true;
    }
    cv_.notify_all();
    if (syncer_.joinable()) syncer_.join();
    if (wal_) {
      (void)wal_->sync();  // a clean close persists everything, whatever the policy
      (void)wal_->close();
    }
  }

  Status recover() {
    const std::string marker = path_ + "/" + kMarkerName;
    const bool exists = env_->fileExists(marker);
    if (exists && opts_.error_if_exists) return Status::invalidArgument("database already exists: " + path_);
    if (!exists) {
      if (!opts_.create_if_missing) return Status::invalidArgument("database does not exist: " + path_);
      if (Status s = env_->createDirs(path_); !s.isOk()) return s;
      std::unique_ptr<WritableFile> f;
      if (Status s = env_->newWritableFile(marker, false, &f); !s.isOk()) return s;
      if (Status s = f->append("stratadb format 1\n"); !s.isOk()) return s;
      if (Status s = f->sync(); !s.isOk()) return s;
      if (Status s = f->close(); !s.isOk()) return s;
      if (Status s = env_->syncDir(path_); !s.isOk()) return s;
    }

    std::vector<std::string> names;
    if (Status s = env_->listDir(path_, &names); !s.isOk()) return s;
    std::vector<std::uint64_t> logs;
    std::uint64_t max_number = 0;
    for (const auto& n : names) {
      std::uint64_t num = 0;
      if (parseNumbered(n, "log", &num)) {
        logs.push_back(num);
        max_number = std::max(max_number, num);
      }
    }
    std::sort(logs.begin(), logs.end());

    // Replaying every log in order is idempotent, so a crash at any point of this
    // procedure (even in the middle of the re-write below) can simply be recovered again.
    for (std::uint64_t num : logs) {
      std::string contents;
      if (Status s = env_->readFile(numberedName(path_, num, "log"), &contents); !s.isOk()) return s;
      WalReplayResult res;
      Status s = replayWal(contents, [&](std::string_view payload) { return applyPayload(payload); }, &res);
      if (!s.isOk()) return s;
    }

    // Re-write the recovered state into a fresh log (dropping any torn tail), then retire the old ones.
    const std::uint64_t number = max_number + 1;
    std::unique_ptr<WritableFile> f;
    if (Status s = env_->newWritableFile(numberedName(path_, number, "log"), false, &f); !s.isOk()) return s;
    wal_ = std::make_unique<WalWriter>(std::move(f));
    for (const auto& [k, v] : mem_) {
      std::string payload;
      encodeEntry(&payload, ValueType::Value, k, v);
      if (Status s = wal_->addRecord(payload); !s.isOk()) return s;
    }
    if (Status s = wal_->sync(); !s.isOk()) return s;
    if (Status s = env_->syncDir(path_); !s.isOk()) return s;
    for (std::uint64_t num : logs) (void)env_->removeFile(numberedName(path_, num, "log"));

    if (opts_.sync_policy == SyncPolicy::Interval) syncer_ = std::thread([this] { syncerLoop(); });
    return Status::ok();
  }

  Status put(Slice key, Slice value) override {
    if (Status s = checkKey(key); !s.isOk()) return s;
    if (value.size() > kMaxValueSize) return Status::invalidArgument("value too large");
    return guarded([&] { return write(ValueType::Value, key, value); });
  }

  Status get(Slice key, std::string* value) override {
    if (value == nullptr) return Status::invalidArgument("value output must not be null");
    if (Status s = checkKey(key); !s.isOk()) return s;
    return guarded([&] {
      std::lock_guard<std::mutex> g(mu_);
      auto it = mem_.find(std::string(key));
      if (it == mem_.end()) return Status::notFound();
      *value = it->second;
      return Status::ok();
    });
  }

  Status del(Slice key) override {
    if (Status s = checkKey(key); !s.isOk()) return s;
    return guarded([&] { return write(ValueType::Deletion, key, {}); });
  }

 private:
  Status applyPayload(std::string_view payload) {
    ValueType type;
    std::string_view key, value;
    if (!decodeEntry(payload, &type, &key, &value)) return Status::corruption("undecodable WAL entry");
    apply(type, key, value);
    return Status::ok();
  }

  void apply(ValueType type, std::string_view key, std::string_view value) {
    if (type == ValueType::Value) {
      mem_[std::string(key)] = std::string(value);
    } else {
      mem_.erase(std::string(key));
    }
  }

  Status write(ValueType type, Slice key, Slice value) {
    std::lock_guard<std::mutex> g(mu_);
    if (!bg_error_.isOk()) return bg_error_;
    std::string payload;
    encodeEntry(&payload, type, key, value);
    // A failed append may leave a torn record at the log tail; anything written after it
    // would be unreachable on replay, so the error is sticky.
    if (Status s = wal_->addRecord(payload); !s.isOk()) return bg_error_ = s;
    if (opts_.sync_policy == SyncPolicy::Always) {
      if (Status s = wal_->sync(); !s.isOk()) return bg_error_ = s;
    } else {
      unsynced_ = true;
    }
    apply(type, key, value);  // only acknowledged (logged) writes become visible
    return Status::ok();
  }

  void syncerLoop() {
    std::unique_lock<std::mutex> lk(mu_);
    while (!stop_) {
      cv_.wait_for(lk, std::chrono::milliseconds(opts_.sync_interval_ms), [&] { return stop_; });
      if (stop_) break;
      if (unsynced_ && bg_error_.isOk()) {
        if (Status s = wal_->sync(); !s.isOk()) bg_error_ = s; else unsynced_ = false;
      }
    }
  }

  const std::string path_;
  const Options opts_;
  Env* env_;
  std::unique_ptr<Env> owned_env_;

  std::mutex mu_;
  std::condition_variable cv_;
  bool stop_ = false;
  bool unsynced_ = false;
  Status bg_error_;
  std::map<std::string, std::string> mem_;
  std::unique_ptr<WalWriter> wal_;
  std::thread syncer_;
};

}  // namespace

Status DB::open(const std::string& path, const Options& options, std::unique_ptr<DB>* db) {
  if (db == nullptr) return Status::invalidArgument("db output must not be null");
  if (path.empty()) return Status::invalidArgument("path must not be empty");
  return guarded([&] {
    Env* env = options.env;
    std::unique_ptr<Env> owned;
    if (env == nullptr) {
      if (options.in_memory) {
        owned = std::make_unique<MemEnv>();
        env = owned.get();
      } else {
        env = Env::defaultEnv();
      }
    }
    auto impl = std::make_unique<DBImpl>(path, options, env, std::move(owned));
    if (Status s = impl->recover(); !s.isOk()) return s;
    *db = std::move(impl);
    return Status::ok();
  });
}

}  // namespace strata
