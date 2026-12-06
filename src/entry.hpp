#pragma once
#include <cstdint>
#include <string>
#include <string_view>

#include "coding.hpp"

namespace strata {

enum class ValueType : std::uint8_t { Deletion = 0, Value = 1 };

// WAL payload of one operation:
//   [type: 1][key_len: 4][key][value_len: 4][value]   (value_len is 0 for deletions)
inline void encodeEntry(std::string* dst, ValueType type, std::string_view key, std::string_view value) {
  dst->push_back(static_cast<char>(type));
  putFixed32(dst, static_cast<std::uint32_t>(key.size()));
  dst->append(key);
  putFixed32(dst, static_cast<std::uint32_t>(value.size()));
  dst->append(value);
}

/// Consumes one entry from the front of `*in` (used for blocks that hold many entries).
inline bool readEntry(std::string_view* in, ValueType* type, std::string_view* key, std::string_view* value) {
  std::string_view rest = *in;
  if (rest.size() < 1 + 4) return false;
  const auto t = static_cast<unsigned char>(rest[0]);
  if (t > 1) return false;
  const std::uint32_t klen = decodeFixed32(rest.data() + 1);
  rest.remove_prefix(5);
  if (rest.size() < klen) return false;
  const std::string_view k = rest.substr(0, klen);
  rest.remove_prefix(klen);
  if (rest.size() < 4) return false;
  const std::uint32_t vlen = decodeFixed32(rest.data());
  rest.remove_prefix(4);
  if (rest.size() < vlen) return false;
  *key = k;
  *value = rest.substr(0, vlen);
  rest.remove_prefix(vlen);
  *type = static_cast<ValueType>(t);
  *in = rest;
  return true;
}

/// Decodes a buffer that holds exactly one entry (a WAL payload).
inline bool decodeEntry(std::string_view in, ValueType* type, std::string_view* key, std::string_view* value) {
  return readEntry(&in, type, key, value) && in.empty();
}

enum class LookupState { Absent, Found, Deleted };

}  // namespace strata
