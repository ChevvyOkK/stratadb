#include "bloom.hpp"

#include <algorithm>

namespace strata {

std::uint64_t BloomFilter::hashKey(std::string_view key) {
  std::uint64_t h = 0xcbf29ce484222325ULL;  // FNV-1a, followed by a finalizer to mix the high bits
  for (char ch : key) {
    h ^= static_cast<unsigned char>(ch);
    h *= 0x100000001b3ULL;
  }
  h ^= h >> 32;
  h *= 0x9E3779B97F4A7C15ULL;
  h ^= h >> 29;
  return h;
}

std::string BloomFilter::build(const std::vector<std::uint64_t>& key_hashes, int bits_per_key) {
  const std::uint64_t want_bits = std::max<std::uint64_t>(64, key_hashes.size() * static_cast<std::uint64_t>(bits_per_key));
  const std::uint64_t bytes = (want_bits + 7) / 8;
  const std::uint64_t nbits = bytes * 8;
  const int k = std::clamp(static_cast<int>(bits_per_key * 0.69), 1, 30);  // ln 2 * bits/key minimizes the FP rate
  std::string data(static_cast<std::size_t>(bytes), '\0');
  for (std::uint64_t h : key_hashes) {
    const std::uint64_t h1 = h & 0xffffffffULL;
    const std::uint64_t h2 = (h >> 32) | 1ULL;
    for (int i = 0; i < k; ++i) {
      const std::uint64_t bit = (h1 + static_cast<std::uint64_t>(i) * h2) % nbits;
      data[static_cast<std::size_t>(bit / 8)] = static_cast<char>(data[static_cast<std::size_t>(bit / 8)] | (1 << (bit % 8)));
    }
  }
  data.push_back(static_cast<char>(k));
  return data;
}

std::shared_ptr<const BloomFilter> BloomFilter::parse(std::string data) {
  if (data.size() < 2) return nullptr;
  const auto k = static_cast<std::uint32_t>(static_cast<unsigned char>(data.back()));
  if (k < 1 || k > 30) return nullptr;
  return std::shared_ptr<const BloomFilter>(new BloomFilter(std::move(data), k));
}

bool BloomFilter::mayContain(std::string_view key) const {
  const std::uint64_t h = hashKey(key);
  const std::uint64_t h1 = h & 0xffffffffULL;
  const std::uint64_t h2 = (h >> 32) | 1ULL;
  for (std::uint32_t i = 0; i < k_; ++i) {
    const std::uint64_t bit = (h1 + static_cast<std::uint64_t>(i) * h2) % nbits_;
    if ((static_cast<unsigned char>(data_[static_cast<std::size_t>(bit / 8)]) & (1u << (bit % 8))) == 0) return false;
  }
  return true;
}

}  // namespace strata
