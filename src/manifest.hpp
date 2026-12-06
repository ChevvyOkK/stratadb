#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "strata/env.hpp"

namespace strata {

/// The MANIFEST is a complete snapshot of the database's metadata, replaced atomically
/// (write MANIFEST.tmp, fsync, rename over MANIFEST, fsync the directory). A reader therefore
/// sees either the old or the new snapshot, never a mix. See docs/format.md.
///
/// Layout (little endian):
///   magic u64 | format_version u32 | next_file u64 | log_number u64 | num_tables u32 |
///   num_tables x { file_number u64 | tier u32 } (newest table first) | crc32c u32 (of all preceding bytes)
struct ManifestData {
  struct TableRef {
    std::uint64_t number = 0;
    std::uint32_t tier = 0;
  };
  std::uint64_t next_file = 1;
  /// Write-ahead logs numbered below this are fully reflected in the tables and must be ignored.
  std::uint64_t log_number = 0;
  std::vector<TableRef> tables;
};

constexpr const char* kManifestName = "MANIFEST";
constexpr const char* kManifestTmpName = "MANIFEST.tmp";

std::string encodeManifest(const ManifestData& m);
Status decodeManifest(std::string_view data, ManifestData* m);
Status writeManifest(Env* env, const std::string& dir, const ManifestData& m);

}  // namespace strata
