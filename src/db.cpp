#include "strata/db.hpp"

#include <exception>
#include <map>

namespace strata {
namespace {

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

class DBImpl final : public DB {
 public:
  Status put(Slice key, Slice value) override {
    if (Status s = checkKey(key); !s.isOk()) return s;
    if (value.size() > kMaxValueSize) return Status::invalidArgument("value too large");
    return guarded([&] {
      map_[std::string(key)] = std::string(value);
      return Status::ok();
    });
  }

  Status get(Slice key, std::string* value) override {
    if (value == nullptr) return Status::invalidArgument("value output must not be null");
    if (Status s = checkKey(key); !s.isOk()) return s;
    return guarded([&] {
      auto it = map_.find(std::string(key));
      if (it == map_.end()) return Status::notFound();
      *value = it->second;
      return Status::ok();
    });
  }

  Status del(Slice key) override {
    if (Status s = checkKey(key); !s.isOk()) return s;
    return guarded([&] {
      map_.erase(std::string(key));
      return Status::ok();
    });
  }

 private:
  std::map<std::string, std::string> map_;
};

}  // namespace

Status DB::open(const std::string& path, const Options& options, std::unique_ptr<DB>* db) {
  if (db == nullptr) return Status::invalidArgument("db output must not be null");
  if (path.empty()) return Status::invalidArgument("path must not be empty");
  if (!options.in_memory) return Status::notSupported("on-disk databases arrive with the WAL (M2)");
  return guarded([&] {
    db->reset(new DBImpl());
    return Status::ok();
  });
}

}  // namespace strata
