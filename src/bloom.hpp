#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace strata {

/// Bloom filter stored in an SSTable's filter block.
/// Layout: [bit array: N bytes][num_probes: 1 byte]. Probe positions use double hashing
/// (h1 + i*h2) derived from one 64-bit key hash, so a key is hashed once per table.
class BloomFilter {
 public:
  static std::uint64_t hashKey(std::string_view key);
  static std::string build(const std::vector<std::uint64_t>& key_hashes, int bits_per_key);
  /// Returns nullptr if `data` is not a well-formed filter.
  static std::shared_ptr<const BloomFilter> parse(std::string data);

  /// false means the key is definitely absent; true means "maybe present".
  bool mayContain(std::string_view key) const;

 private:
  BloomFilter(std::string data, std::uint32_t k) : data_(std::move(data)), k_(k), nbits_((data_.size() - 1) * 8) {}
  std::string data_;
  std::uint32_t k_;
  std::uint64_t nbits_;
};

}  // namespace strata
