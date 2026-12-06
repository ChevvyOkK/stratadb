#pragma once
#include <memory>
#include <string>
#include <string_view>

#include "strata/options.hpp"
#include "strata/status.hpp"

namespace strata {

using Slice = std::string_view;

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
  /// Writes the memtable out as an SSTable now (normally done automatically when it fills up).
  virtual Status flush() = 0;
  /// Introspection for tests and tooling. Known names: "strata.num-tables",
  /// "strata.num-flushes", "strata.memtable-bytes". Returns false for unknown names.
  virtual bool getProperty(Slice name, std::string* value) = 0;
};

}  // namespace strata
