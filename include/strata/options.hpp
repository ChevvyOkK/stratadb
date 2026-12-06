#pragma once
#include <cstddef>

namespace strata {

/// Keys and values are arbitrary byte strings (embedded NULs are fine).
/// Keys are ordered by unsigned lexicographic byte comparison.
constexpr std::size_t kMaxKeySize = 64 * 1024;          // 1 .. 65536 bytes; the empty key is invalid
constexpr std::size_t kMaxValueSize = 16 * 1024 * 1024;  // 0 .. 16 MiB; an empty value is valid

struct Options {
  /// Create the database if it does not exist.
  bool create_if_missing = true;
  /// Fail if the database already exists.
  bool error_if_exists = false;
  /// Keep everything in memory (the path is only a label). Used by tests and benchmarks.
  bool in_memory = false;
};

}  // namespace strata
