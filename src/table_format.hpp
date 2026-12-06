#pragma once
#include <cstdint>

namespace strata {

// SSTable file layout (see docs/format.md):
//   [data block][crc32c:4] ... [index block][crc32c:4] [filter block][crc32c:4] [footer:48]
// A block is a run of entries encoded like WAL entries (see entry.hpp). The CRC covers the
// block contents. Index entries map the last key of each data block to its BlockHandle.
//
// Footer (48 bytes, little endian):
//   filter_offset u64 | filter_size u32 | index_offset u64 | index_size u32 |
//   num_entries u64 | format_version u32 | footer_crc u32 (over the preceding 36 bytes) | magic u64
constexpr std::uint64_t kTableMagic = 0x5354524154414442ULL;  // "STRATADB"
constexpr std::uint32_t kTableFormatVersion = 1;
constexpr std::size_t kFooterSize = 48;
constexpr std::size_t kBlockCrcSize = 4;
constexpr std::size_t kBlockHandleSize = 12;

struct BlockHandle {
  std::uint64_t offset = 0;
  std::uint32_t size = 0;  // contents only; the CRC follows it on disk
};

}  // namespace strata
