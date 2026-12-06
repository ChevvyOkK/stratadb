#include "wal.hpp"

#include "coding.hpp"
#include "crc32c.hpp"

namespace strata {

Status WalWriter::addRecord(std::string_view payload) {
  if (payload.size() > kWalMaxPayload) return Status::invalidArgument("WAL record too large");
  std::string buf;
  buf.reserve(kWalHeaderSize + payload.size());
  buf.append(4, '\0');  // crc placeholder
  putFixed32(&buf, static_cast<std::uint32_t>(payload.size()));
  buf.append(payload);
  const std::uint32_t crc = crc32c(buf.data() + 4, buf.size() - 4);
  for (int i = 0; i < 4; ++i) buf[static_cast<std::size_t>(i)] = static_cast<char>((crc >> (8 * i)) & 0xffu);
  return file_->append(buf);
}

Status replayWal(std::string_view contents, const std::function<Status(std::string_view)>& fn,
                 WalReplayResult* result) {
  WalReplayResult r;
  std::size_t pos = 0;
  while (contents.size() - pos >= kWalHeaderSize) {
    const char* p = contents.data() + pos;
    const std::uint32_t stored = decodeFixed32(p);
    const std::uint32_t len = decodeFixed32(p + 4);
    if (len > kWalMaxPayload) break;
    if (contents.size() - pos - kWalHeaderSize < len) break;  // truncated payload
    if (crc32c(p + 4, 4 + static_cast<std::size_t>(len)) != stored) break;
    if (Status s = fn(std::string_view(p + kWalHeaderSize, len)); !s.isOk()) return s;
    pos += kWalHeaderSize + len;
    ++r.records;
  }
  r.valid_bytes = pos;
  r.discarded_bytes = contents.size() - pos;
  if (result != nullptr) *result = r;
  return Status::ok();
}

}  // namespace strata
