#pragma once
#include <string_view>

#include "entry.hpp"
#include "strata/status.hpp"

namespace strata {

/// Internal sorted cursor over (key, type, value) entries, tombstones included.
class InternalIter {
 public:
  virtual ~InternalIter() = default;
  virtual bool valid() const = 0;
  virtual void seekToFirst() = 0;
  /// Positions at the first entry with key >= target.
  virtual void seek(std::string_view target) = 0;
  virtual void next() = 0;
  virtual std::string_view key() const = 0;
  virtual std::string_view value() const = 0;
  virtual ValueType type() const = 0;
  /// Non-ok if the cursor stopped because of an I/O or corruption error.
  virtual Status status() const = 0;
};

}  // namespace strata
