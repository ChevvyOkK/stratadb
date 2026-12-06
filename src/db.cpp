#include "strata/db.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <atomic>
#include <thread>
#include <vector>

#include "entry.hpp"
#include "memtable.hpp"
#include "manifest.hpp"
#include "merge_iter.hpp"
#include "table.hpp"
#include "version.hpp"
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

/// Public iterator: a merged view of the memtable snapshot and the tables, with tombstones hidden.
class DBIterator final : public Iterator {
 public:
  DBIterator(std::unique_ptr<InternalIter> it, std::shared_ptr<const Version> keep_alive)
      : it_(std::move(it)), keep_alive_(std::move(keep_alive)) {}
  bool valid() const override { return it_->valid(); }
  void seekToFirst() override {
    it_->seekToFirst();
    skipDeleted();
  }
  void seek(Slice target) override {
    it_->seek(target);
    skipDeleted();
  }
  void next() override {
    it_->next();
    skipDeleted();
  }
  Slice key() const override { return it_->key(); }
  Slice value() const override { return it_->value(); }
  Status status() const override { return it_->status(); }

 private:
  void skipDeleted() {
    while (it_->valid() && it_->type() == ValueType::Deletion) it_->next();
  }
  std::unique_ptr<InternalIter> it_;
  std::shared_ptr<const Version> keep_alive_;  // keeps the tables (and their files) alive
};

class DBImpl final : public DB {
 public:
  DBImpl(std::string path, Options opts, Env* env, std::unique_ptr<Env> owned_env)
      : path_(std::move(path)), opts_(opts), env_(env), owned_env_(std::move(owned_env)) {}

  ~DBImpl() override {
    {
      std::lock_guard<std::mutex> g(write_mu_);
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

    // 1. The MANIFEST says which tables are live and which logs are already covered by them.
    ManifestData manifest;
    const std::string manifest_path = path_ + "/" + kManifestName;
    if (env_->fileExists(manifest_path)) {
      std::string data;
      if (Status s = env_->readFile(manifest_path, &data); !s.isOk()) return s;
      if (Status s = decodeManifest(data, &manifest); !s.isOk()) return s;
    }

    // 2. Classify the directory. Anything the MANIFEST does not know about is a leftover of a
    //    crashed flush/compaction (or an obsolete input) and is deleted.
    std::vector<std::string> names;
    if (Status s = env_->listDir(path_, &names); !s.isOk()) return s;
    std::set<std::uint64_t> live;
    for (const auto& t : manifest.tables) live.insert(t.number);
    std::vector<std::uint64_t> logs;
    std::uint64_t max_number = manifest.next_file > 0 ? manifest.next_file - 1 : 0;
    for (const auto& n : names) {
      std::uint64_t num = 0;
      if (n == kManifestTmpName) {
        (void)env_->removeFile(path_ + "/" + n);
      } else if (parseNumbered(n, "tmp", &num)) {
        (void)env_->removeFile(path_ + "/" + n);
        max_number = std::max(max_number, num);
      } else if (parseNumbered(n, "sst", &num)) {
        max_number = std::max(max_number, num);
        if (live.count(num) == 0) (void)env_->removeFile(path_ + "/" + n);
      } else if (parseNumbered(n, "log", &num)) {
        max_number = std::max(max_number, num);
        if (num < manifest.log_number) {
          (void)env_->removeFile(path_ + "/" + n);
        } else {
          logs.push_back(num);
        }
      }
    }
    std::sort(logs.begin(), logs.end());
    next_file_ = max_number + 1;

    // 3. Open the live tables in manifest order (newest first).
    auto version = std::make_shared<Version>();
    for (const auto& ref : manifest.tables) {
      std::shared_ptr<Table> t;
      if (Status s = Table::open(env_, numberedName(path_, ref.number, "sst"), ref.number, &t); !s.isOk()) {
        return Status::corruption("cannot open table " + std::to_string(ref.number) + " listed in MANIFEST: " + s.toString());
      }
      t->setTier(ref.tier);
      version->tables.push_back(std::move(t));
    }
    version_ = std::move(version);

    // 4. Replay the logs that are not yet in tables. Replaying is idempotent, so a crash at any
    //    point of this procedure (even half-way through the re-write below) is simply recovered again.
    for (std::uint64_t num : logs) {
      std::string contents;
      if (Status s = env_->readFile(numberedName(path_, num, "log"), &contents); !s.isOk()) return s;
      WalReplayResult res;
      Status s = replayWal(contents, [&](std::string_view payload) { return applyPayload(payload); }, &res);
      if (!s.isOk()) return s;
    }

    // 5. Re-write the recovered state into a fresh log (dropping any torn tail), make the MANIFEST
    //    point at it, then retire the old logs.
    const std::uint64_t number = next_file_++;
    std::unique_ptr<WritableFile> f;
    if (Status s = env_->newWritableFile(numberedName(path_, number, "log"), false, &f); !s.isOk()) return s;
    wal_ = std::make_unique<WalWriter>(std::move(f));
    cur_log_number_ = number;
    for (const auto& [k, e] : mem_.entries()) {
      std::string payload;
      encodeEntry(&payload, e.type, k, e.value);
      if (Status s = wal_->addRecord(payload); !s.isOk()) return s;
    }
    if (Status s = wal_->sync(); !s.isOk()) return s;
    if (Status s = env_->syncDir(path_); !s.isOk()) return s;
    if (Status s = commitManifest(*version_, number); !s.isOk()) return s;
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
      // Look at the memtable and take a reference to the table set under one shared lock, so
      // both belong to the same instant. The (slow) table reads then run without any lock:
      // tables are immutable and the Version keeps them alive.
      std::shared_ptr<const Version> v;
      {
        std::shared_lock<std::shared_mutex> lk(state_mu_);
        switch (mem_.get(key, value)) {
          case LookupState::Found: return Status::ok();
          case LookupState::Deleted: return Status::notFound();
          case LookupState::Absent: break;
        }
        v = version_;
      }
      for (const auto& t : v->tables) {  // newest first: the first table that knows the key wins
        LookupState st;
        if (Status s = t->get(key, &st, value); !s.isOk()) return s;
        if (st == LookupState::Found) return Status::ok();
        if (st == LookupState::Deleted) return Status::notFound();
      }
      return Status::notFound();
    });
  }

  std::unique_ptr<Iterator> newIterator() override {
    std::shared_lock<std::shared_mutex> lk(state_mu_);
    std::vector<std::unique_ptr<InternalIter>> children;
    children.push_back(VectorIter::fromMemTable(mem_));
    for (const auto& t : version_->tables) children.push_back(t->newIterator());
    return std::make_unique<DBIterator>(std::make_unique<MergingIter>(std::move(children)), version_);
  }

  Status flush() override {
    return guarded([&] {
      std::lock_guard<std::mutex> g(write_mu_);
      if (!bg_error_.isOk()) return bg_error_;
      Status s = flushLocked();
      if (!s.isOk()) bg_error_ = s;
      return s;
    });
  }

  bool getProperty(Slice name, std::string* value) override {
    std::shared_lock<std::shared_mutex> lk(state_mu_);
    if (name == "strata.num-tables") *value = std::to_string(version_->tables.size());
    else if (name == "strata.num-flushes") *value = std::to_string(num_flushes_.load());
    else if (name == "strata.bloom-negatives") {
      std::uint64_t n = 0;
      for (const auto& t : version_->tables) n += t->filterNegatives();
      *value = std::to_string(n);
    }
    else if (name == "strata.num-compactions") *value = std::to_string(num_compactions_.load());
    else if (name == "strata.table-entries") {
      std::uint64_t n = 0;
      for (const auto& t : version_->tables) n += t->numEntries();
      *value = std::to_string(n);
    }
    else if (name == "strata.tiers") {
      value->clear();
      for (const auto& t : version_->tables) *value += (value->empty() ? "" : ",") + std::to_string(t->tier());
    }
    else if (name == "strata.memtable-bytes") *value = std::to_string(mem_.bytes());
    else return false;
    return true;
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
    mem_.apply(type, key, value);
    return Status::ok();
  }

  Status write(ValueType type, Slice key, Slice value) {
    std::lock_guard<std::mutex> g(write_mu_);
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
    {
      std::unique_lock<std::shared_mutex> lk(state_mu_);  // readers are blocked only for this insert
      mem_.apply(type, key, value);  // only acknowledged (logged) writes become visible
    }
    if (mem_.bytes() >= opts_.memtable_bytes) {
      // The write itself is durable in the log; a failed flush poisons later writes instead.
      if (Status s = flushLocked(); !s.isOk()) bg_error_ = s;
    }
    return Status::ok();
  }

  Status commitManifest(const Version& v, std::uint64_t log_number) {
    ManifestData m;
    m.next_file = next_file_;
    m.log_number = log_number;
    for (const auto& t : v.tables) m.tables.push_back({t->number(), t->tier()});
    return writeManifest(env_, path_, m);
  }

  /// Writes `iter`'s entries (skipping tombstones if `drop_tombstones`) into a new table file.
  /// `*out` stays null if nothing was written. Crash-safe: the file appears under its final
  /// name only after an fsync and an atomic rename.
  Status buildTable(InternalIter* iter, bool drop_tombstones, std::shared_ptr<Table>* out) {
    const std::uint64_t number = next_file_++;
    const std::string tmp = numberedName(path_, number, "tmp");
    const std::string fin = numberedName(path_, number, "sst");
    std::uint64_t entries = 0;
    {
      std::unique_ptr<WritableFile> f;
      if (Status s = env_->newWritableFile(tmp, false, &f); !s.isOk()) return s;
      TableBuilder b(std::move(f), opts_.block_size, opts_.bloom_bits_per_key);
      Status s;
      for (; iter->valid(); iter->next()) {
        if (drop_tombstones && iter->type() == ValueType::Deletion) continue;
        s = b.add(iter->type(), iter->key(), iter->value());
        if (!s.isOk()) break;
      }
      if (s.isOk()) s = iter->status();
      entries = b.numEntries();
      if (s.isOk() && entries > 0) s = b.finish();
      if (!s.isOk()) {
        (void)env_->removeFile(tmp);
        return s;
      }
    }
    if (entries == 0) {
      (void)env_->removeFile(tmp);
      return Status::ok();
    }
    if (Status s = env_->renameFile(tmp, fin); !s.isOk()) return s;
    if (Status s = env_->syncDir(path_); !s.isOk()) return s;
    return Table::open(env_, fin, number, out);
  }

  /// Turns the memtable into a tier-0 SSTable and retires its log. The MANIFEST rename is the
  /// commit point: before it, recovery replays the old log (the new table is an unlisted orphan
  /// and is deleted); after it, the old log is ignored. Either way no data is lost or duplicated.
  Status flushLocked() {
    if (mem_.empty()) return Status::ok();
    const std::uint64_t log_no = next_file_++;
    std::unique_ptr<WritableFile> logf;
    if (Status s = env_->newWritableFile(numberedName(path_, log_no, "log"), false, &logf); !s.isOk()) return s;
    auto it = VectorIter::fromMemTable(mem_);
    it->seekToFirst();
    std::shared_ptr<Table> table;
    if (Status s = buildTable(it.get(), false, &table); !s.isOk()) return s;
    auto nv = std::make_shared<Version>();
    nv->tables.push_back(std::move(table));  // memtable is non-empty, so a table was produced
    nv->tables.insert(nv->tables.end(), version_->tables.begin(), version_->tables.end());
    if (Status s = commitManifest(*nv, log_no); !s.isOk()) return s;

    {
      std::unique_lock<std::shared_mutex> lk(state_mu_);  // swap table set and empty the memtable atomically
      version_ = std::move(nv);
      mem_.clear();
    }
    ++num_flushes_;
    (void)wal_->sync();
    (void)wal_->close();
    const std::string old = numberedName(path_, cur_log_number_, "log");
    wal_ = std::make_unique<WalWriter>(std::move(logf));
    cur_log_number_ = log_no;
    unsynced_ = false;
    (void)env_->removeFile(old);  // harmless if it fails: the MANIFEST already says it is obsolete
    return maybeCompactLocked();
  }

  /// Tiered compaction: while `compaction_trigger` or more adjacent tables share a tier, merge
  /// them into one table of the next tier. Adjacent (not merely same-tier) keeps the
  /// newest-first order of the table list valid. Tombstones are dropped only when the run
  /// includes the oldest table, because only then nothing older can be resurrected.
  Status maybeCompactLocked() {
    if (opts_.compaction_trigger < 2) return Status::ok();
    for (;;) {
      const auto& tables = version_->tables;
      std::size_t begin = 0, end = 0;
      for (std::size_t i = 0; i < tables.size();) {
        std::size_t j = i;
        while (j < tables.size() && tables[j]->tier() == tables[i]->tier()) ++j;
        if (j - i >= opts_.compaction_trigger) {
          begin = i;
          end = j;
          break;
        }
        i = j;
      }
      if (end == 0) return Status::ok();
      if (Status s = compactRun(begin, end); !s.isOk()) return s;
    }
  }

  Status compactRun(std::size_t begin, std::size_t end) {
    const auto& tables = version_->tables;
    const bool bottom = end == tables.size();
    std::vector<std::unique_ptr<InternalIter>> children;
    for (std::size_t i = begin; i < end; ++i) children.push_back(tables[i]->newIterator());
    MergingIter merged(std::move(children));
    merged.seekToFirst();
    std::shared_ptr<Table> out;
    if (Status s = buildTable(&merged, bottom, &out); !s.isOk()) return s;
    if (out) out->setTier(tables[begin]->tier() + 1);

    auto nv = std::make_shared<Version>();
    nv->tables.assign(tables.begin(), tables.begin() + static_cast<std::ptrdiff_t>(begin));
    if (out) nv->tables.push_back(out);
    nv->tables.insert(nv->tables.end(), tables.begin() + static_cast<std::ptrdiff_t>(end), tables.end());
    if (Status s = commitManifest(*nv, cur_log_number_); !s.isOk()) return s;

    // Committed. The inputs are deleted once the last reader (iterator, in-flight get) lets go.
    for (std::size_t i = begin; i < end; ++i) tables[i]->markObsolete();
    {
      std::unique_lock<std::shared_mutex> lk(state_mu_);
      version_ = std::move(nv);
    }
    ++num_compactions_;
    return Status::ok();
  }

  void syncerLoop() {
    std::unique_lock<std::mutex> lk(write_mu_);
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

  // Locking: `write_mu_` serializes writers, flushes and compactions (all file I/O happens under
  // it only). `state_mu_` guards `mem_` and `version_` and is held exclusively just for the
  // in-memory mutation, so readers never wait for disk I/O. Lock order: write_mu_ -> state_mu_.
  std::mutex write_mu_;
  mutable std::shared_mutex state_mu_;
  std::condition_variable cv_;
  bool stop_ = false;
  bool unsynced_ = false;
  Status bg_error_;
  MemTable mem_;
  std::shared_ptr<const Version> version_ = std::make_shared<Version>();
  std::uint64_t next_file_ = 1;
  std::atomic<std::uint64_t> num_flushes_{0};
  std::atomic<std::uint64_t> num_compactions_{0};
  std::uint64_t cur_log_number_ = 0;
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
