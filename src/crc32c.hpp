#pragma once
#include <cstddef>
#include <cstdint>

namespace strata {

/// CRC-32C (Castagnoli, as in iSCSI/ext4/RocksDB), table-driven. Pass a previous result as
/// `seed` to continue: crc32c(b, nb, crc32c(a, na)) == crc32c(a ++ b).
std::uint32_t crc32c(const void* data, std::size_t n, std::uint32_t seed = 0);

}  // namespace strata
