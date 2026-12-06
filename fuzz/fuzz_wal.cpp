// libFuzzer target: WAL replay, entry decoding and MANIFEST decoding on arbitrary bytes.
// Invariants: no crash/UB/OOM, and replay accounts for every input byte.
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "bloom.hpp"
#include "entry.hpp"
#include "manifest.hpp"
#include "wal.hpp"

using namespace strata;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  const std::string_view in(reinterpret_cast<const char*>(data), size);

  WalReplayResult r;
  std::size_t payload_bytes = 0;
  const Status s = replayWal(
      in,
      [&](std::string_view payload) {
        ValueType t;
        std::string_view k, v;
        if (decodeEntry(payload, &t, &k, &v)) payload_bytes += k.size() + v.size();
        return Status::ok();
      },
      &r);
  if (!s.isOk() || r.valid_bytes + r.discarded_bytes != size) __builtin_trap();
  if (r.records * kWalHeaderSize + payload_bytes > r.valid_bytes + payload_bytes) __builtin_trap();

  ValueType t;
  std::string_view k, v;
  (void)decodeEntry(in, &t, &k, &v);
  ManifestData m;
  (void)decodeManifest(in, &m);
  if (auto bf = BloomFilter::parse(std::string(in))) (void)bf->mayContain("probe");
  return 0;
}
