#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "strata/env.hpp"
#include "strata/status.hpp"

namespace strata {

// WAL record layout (little endian):
//   [crc32c: 4][length: 4][payload: length]
// The CRC covers the 4 length bytes followed by the payload, so a damaged length field
// is detected as well.
constexpr std::size_t kWalHeaderSize = 8;
/// Upper bound for a payload: one entry with a maximal key and value plus its framing.
constexpr std::size_t kWalMaxPayload = 64 * 1024 + 16 * 1024 * 1024 + 16;

class WalWriter {
 public:
  explicit WalWriter(std::unique_ptr<WritableFile> file) : file_(std::move(file)) {}
  Status addRecord(std::string_view payload);
  Status sync() { return file_->sync(); }
  Status close() { return file_->close(); }

 private:
  std::unique_ptr<WritableFile> file_;
};

struct WalReplayResult {
  std::size_t records = 0;          // complete, checksum-valid records handed to the callback
  std::uint64_t valid_bytes = 0;    // length of the valid prefix
  std::uint64_t discarded_bytes = 0;  // tail that was ignored (torn write or corruption)
};

/// Replays the valid prefix of a log. Stops cleanly (returning ok) at the first record that is
/// truncated, oversized or fails its checksum; everything after it is reported as discarded.
/// Returns a non-ok Status only if `fn` fails.
Status replayWal(std::string_view contents, const std::function<Status(std::string_view)>& fn,
                 WalReplayResult* result);

}  // namespace strata
