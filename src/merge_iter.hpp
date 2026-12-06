#pragma once
#include <memory>
#include <string>
#include <vector>

#include "iterator.hpp"
#include "memtable.hpp"

namespace strata {

/// Sorted snapshot of a memtable (a copy, so it stays valid while the memtable changes).
class VectorIter final : public InternalIter {
 public:
  struct Item {
    std::string key;
    ValueType type;
    std::string value;
  };
  explicit VectorIter(std::vector<Item> items) : items_(std::move(items)), pos_(items_.size()) {}
  static std::unique_ptr<VectorIter> fromMemTable(const MemTable& m) {
    std::vector<Item> v;
    v.reserve(m.entries().size());
    for (const auto& [k, e] : m.entries()) v.push_back({k, e.type, e.value});
    return std::make_unique<VectorIter>(std::move(v));
  }
  bool valid() const override { return pos_ < items_.size(); }
  void seekToFirst() override { pos_ = 0; }
  void seek(std::string_view target) override {
    pos_ = 0;
    while (pos_ < items_.size() && items_[pos_].key < target) ++pos_;  // snapshots are small (<= one memtable)
  }
  void next() override { ++pos_; }
  std::string_view key() const override { return items_[pos_].key; }
  std::string_view value() const override { return items_[pos_].value; }
  ValueType type() const override { return items_[pos_].type; }
  Status status() const override { return Status::ok(); }

 private:
  std::vector<Item> items_;
  std::size_t pos_;
};

/// Merges sorted children into one sorted stream. Children are ordered newest first; when the
/// same key appears in several children only the newest entry is surfaced (older ones are
/// skipped). Tombstones are surfaced like any other entry. The number of children is small
/// (memtable + tables), so the minimum is found by a linear scan instead of a heap.
class MergingIter final : public InternalIter {
 public:
  explicit MergingIter(std::vector<std::unique_ptr<InternalIter>> children) : children_(std::move(children)) {}

  bool valid() const override { return cur_ != kNone && status_.isOk(); }
  void seekToFirst() override {
    for (auto& c : children_) c->seekToFirst();
    findSmallest();
  }
  void seek(std::string_view target) override {
    for (auto& c : children_) c->seek(target);
    findSmallest();
  }
  void next() override {
    const std::string current(children_[cur_]->key());
    for (auto& c : children_) {
      if (c->valid() && c->key() == current) c->next();
    }
    findSmallest();
  }
  std::string_view key() const override { return children_[cur_]->key(); }
  std::string_view value() const override { return children_[cur_]->value(); }
  ValueType type() const override { return children_[cur_]->type(); }
  Status status() const override { return status_; }

 private:
  static constexpr std::size_t kNone = static_cast<std::size_t>(-1);

  void findSmallest() {
    cur_ = kNone;
    for (std::size_t i = 0; i < children_.size(); ++i) {
      if (Status s = children_[i]->status(); !s.isOk()) {
        status_ = s;
        cur_ = kNone;
        return;
      }
      if (!children_[i]->valid()) continue;
      // Strict '<': on equal keys the lower index (the newer source) keeps winning.
      if (cur_ == kNone || children_[i]->key() < children_[cur_]->key()) cur_ = i;
    }
  }

  std::vector<std::unique_ptr<InternalIter>> children_;
  std::size_t cur_ = kNone;
  Status status_;
};

}  // namespace strata
