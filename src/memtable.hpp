#pragma once
#include <map>
#include <string>
#include <string_view>

#include "entry.hpp"

namespace strata {

struct MemEntry {
  ValueType type;
  std::string value;
};

/// Sorted in-memory write buffer. A deletion is stored as a tombstone entry so that it can
/// shadow older versions of the key living in SSTables. See docs/adr/0001-memtable.md.
class MemTable {
 public:
  using Map = std::map<std::string, MemEntry, std::less<>>;

  void put(std::string_view key, std::string_view value) { set(key, ValueType::Value, value); }
  void del(std::string_view key) { set(key, ValueType::Deletion, {}); }
  void apply(ValueType type, std::string_view key, std::string_view value) { set(key, type, value); }

  LookupState get(std::string_view key, std::string* value) const {
    auto it = map_.find(key);
    if (it == map_.end()) return LookupState::Absent;
    if (it->second.type == ValueType::Deletion) return LookupState::Deleted;
    *value = it->second.value;
    return LookupState::Found;
  }

  const Map& entries() const { return map_; }
  std::size_t bytes() const { return bytes_; }
  bool empty() const { return map_.empty(); }
  void clear() {
    map_.clear();
    bytes_ = 0;
  }

 private:
  static constexpr std::size_t kOverhead = 48;  // rough per-node cost (tree node + string headers)

  void set(std::string_view key, ValueType type, std::string_view value) {
    auto it = map_.find(key);
    if (it == map_.end()) {
      map_.emplace(std::string(key), MemEntry{type, std::string(value)});
      bytes_ += key.size() + value.size() + kOverhead;
    } else {
      bytes_ = bytes_ - it->second.value.size() + value.size();
      it->second.type = type;
      it->second.value.assign(value);
    }
  }

  Map map_;
  std::size_t bytes_ = 0;
};

}  // namespace strata
