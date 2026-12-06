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

inline bool decodeEntry(std::string_view in, ValueType* type, std::string_view* key, std::string_view* value) {
  if (in.size() < 1 + 4) return false;
  const auto t = static_cast<unsigned char>(in[0]);
  if (t > 1) return false;
  const std::uint32_t klen = decodeFixed32(in.data() + 1);
  std::size_t pos = 5;
  if (in.size() - pos < klen) return false;
  *key = in.substr(pos, klen);
  pos += klen;
  if (in.size() - pos < 4) return false;
  const std::uint32_t vlen = decodeFixed32(in.data() + pos);
  pos += 4;
  if (in.size() - pos != vlen) return false;
  *value = in.substr(pos, vlen);
  *type = static_cast<ValueType>(t);
  return true;
}

}  // namespace strata
