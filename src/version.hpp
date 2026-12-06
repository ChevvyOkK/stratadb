#pragma once
#include <memory>
#include <vector>

#include "table.hpp"

namespace strata {

/// An immutable snapshot of the set of live SSTables, newest first. Readers keep a
/// shared_ptr to a Version, which keeps its tables (and files) alive.
struct Version {
  std::vector<std::shared_ptr<Table>> tables;
};

}  // namespace strata
