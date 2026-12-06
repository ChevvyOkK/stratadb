#pragma once
#include <memory>
#include <string>
#include <string_view>

#include "strata/options.hpp"
#include "strata/status.hpp"

namespace strata {

using Slice = std::string_view;

/// Forward iterator over live keys in ascending order. It reads a consistent snapshot taken when
/// it was created: later writes are not visible. key()/value() stay valid until the next move.
class Iterator {
 public:
  virtual ~Iterator() = default;
  virtual bool valid() const = 0;
  virtual void seekToFirst() = 0;
  /// Positions at the first key >= `target`.
  virtual void seek(Slice target) = 0;
  virtual void next() = 0;
  virtual Slice key() const = 0;
  virtual Slice value() const = 0;
  /// Non-ok if iteration stopped early because of an I/O or corruption error.
  virtual Status status() const = 0;
};

class DB {
 public:
  /// Opens (and possibly creates) the database at `path`.
  static Status open(const std::string& path, const Options& options, std::unique_ptr<DB>* db);

  virtual ~DB() = default;

  /// Inserts or overwrites `key`. InvalidArgument if the key or value violates the size limits.
  virtual Status put(Slice key, Slice value) = 0;
  /// Reads `key` into `*value`. Returns NotFound if the key is absent or deleted.
  virtual Status get(Slice key, std::string* value) = 0;
  /// Deletes `key`. Deleting an absent key is not an error.
  virtual Status del(Slice key) = 0;
  /// Creates an iterator over a snapshot of the database. It starts unpositioned.
  virtual std::unique_ptr<Iterator> newIterator() = 0;
  /// Writes the memtable out as an SSTable now (normally done automatically when it fills up).
  virtual Status flush() = 0;
  /// Introspection for tests and tooling. Known names: "strata.num-tables",
  /// "strata.num-flushes", "strata.memtable-bytes", "strata.bloom-negatives". Returns false for unknown names.
  virtual bool getProperty(Slice name, std::string* value) = 0;
};

}  // namespace strata
