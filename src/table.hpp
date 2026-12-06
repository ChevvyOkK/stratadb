#pragma once
#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "iterator.hpp"
#include "strata/env.hpp"
#include "table_format.hpp"

namespace strata {

/// Writes an SSTable. Keys must be added in strictly increasing order.
class TableBuilder {
 public:
  TableBuilder(std::unique_ptr<WritableFile> file, std::size_t block_size);
  ~TableBuilder();
  Status add(ValueType type, std::string_view key, std::string_view value);
  /// Writes the last block, index, filter and footer, then fsyncs and closes the file.
  Status finish();
  std::uint64_t numEntries() const { return num_entries_; }
  std::uint64_t fileSize() const { return offset_; }

 private:
  Status flushBlock();
  Status writeBlock(const std::string& contents, BlockHandle* handle);

  std::unique_ptr<WritableFile> file_;
  std::size_t block_size_;
  std::string block_;
  std::string last_key_;
  std::string index_;
  std::uint64_t offset_ = 0;
  std::uint64_t num_entries_ = 0;
  bool finished_ = false;
};

/// Immutable, thread-safe SSTable reader. The file is deleted from disk when the last
/// reference to an obsolete table goes away.
class Table : public std::enable_shared_from_this<Table> {
 public:
  static Status open(Env* env, const std::string& path, std::uint64_t number, std::shared_ptr<Table>* out);
  ~Table();

  std::uint64_t number() const { return number_; }
  std::uint64_t fileSize() const { return file_->size(); }
  std::uint64_t numEntries() const { return num_entries_; }
  /// Largest key in the table (empty table: empty string).
  const std::string& largestKey() const { return index_.empty() ? empty_ : index_.back().last_key; }

  /// Point lookup. `*state` is Absent when the key is not in this table.
  Status get(std::string_view key, LookupState* state, std::string* value) const;
  std::unique_ptr<InternalIter> newIterator() const;

  void markObsolete() { obsolete_.store(true); }

  struct IndexEntry {
    std::string last_key;
    BlockHandle handle;
  };
  struct BlockEntry {
    ValueType type;
    std::string key;
    std::string value;
  };
  /// Reads, verifies and decodes one data block.
  Status readBlock(const BlockHandle& h, std::vector<BlockEntry>* out) const;
  const std::vector<IndexEntry>& index() const { return index_; }

 private:
  Table() = default;
  Status init();

  Env* env_ = nullptr;
  std::string path_;
  std::uint64_t number_ = 0;
  std::unique_ptr<RandomAccessFile> file_;
  std::vector<IndexEntry> index_;
  std::uint64_t num_entries_ = 0;
  std::string empty_;
  std::atomic<bool> obsolete_{false};
};

}  // namespace strata
