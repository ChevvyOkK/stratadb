#include <ostream>
#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "crc32c.hpp"
#include "entry.hpp"
#include "strata/env.hpp"
#include "wal.hpp"

using namespace strata;

TEST_CASE("crc32c known vectors") {
  CHECK(crc32c("123456789", 9) == 0xE3069283u);  // the standard CRC-32C check value
  CHECK(crc32c("", 0) == 0u);
  const std::string zeros(32, '\0');
  CHECK(crc32c(zeros.data(), zeros.size()) == 0x8A9136AAu);  // RFC 3720 B.4
}

TEST_CASE("crc32c is incremental") {
  const std::string a = "hello, ", b = "world";
  CHECK(crc32c(b.data(), b.size(), crc32c(a.data(), a.size())) == crc32c("hello, world", 12));
}

TEST_CASE("entry encoding round trip and rejection of garbage") {
  std::string buf;
  encodeEntry(&buf, ValueType::Value, "key", "value");
  ValueType t;
  std::string_view k, v;
  REQUIRE(decodeEntry(buf, &t, &k, &v));
  CHECK(t == ValueType::Value);
  CHECK(k == "key");
  CHECK(v == "value");
  for (std::size_t n = 0; n < buf.size(); ++n) CHECK_FALSE(decodeEntry(std::string_view(buf).substr(0, n), &t, &k, &v));
  buf[0] = 7;
  CHECK_FALSE(decodeEntry(buf, &t, &k, &v));
}

namespace {

std::string makeLog(const std::vector<std::string>& payloads, std::vector<std::size_t>* boundaries) {
  MemEnv env;
  std::unique_ptr<WritableFile> f;
  REQUIRE(env.newWritableFile("w", false, &f).isOk());
  WalWriter w(std::move(f));
  std::size_t total = 0;
  for (const auto& p : payloads) {
    REQUIRE(w.addRecord(p).isOk());
    total += kWalHeaderSize + p.size();
    if (boundaries) boundaries->push_back(total);
  }
  std::string out;
  REQUIRE(env.readFile("w", &out).isOk());
  return out;
}

std::vector<std::string> replayAll(const std::string& log, WalReplayResult* res) {
  std::vector<std::string> got;
  REQUIRE(replayWal(log, [&](std::string_view p) { got.emplace_back(p); return Status::ok(); }, res).isOk());
  return got;
}

}  // namespace

TEST_CASE("WAL replays what was written") {
  const std::vector<std::string> in = {"a", "", std::string(1000, 'x'), std::string("\0\1\2", 3)};
  std::vector<std::size_t> bounds;
  const std::string log = makeLog(in, &bounds);
  WalReplayResult res;
  CHECK(replayAll(log, &res) == in);
  CHECK(res.records == in.size());
  CHECK(res.valid_bytes == log.size());
  CHECK(res.discarded_bytes == 0);
}

TEST_CASE("WAL truncated at every byte offset replays exactly the whole records before it") {
  const std::vector<std::string> in = {"first", "second record", "", "fourth"};
  std::vector<std::size_t> bounds;
  const std::string log = makeLog(in, &bounds);
  for (std::size_t cut = 0; cut <= log.size(); ++cut) {
    std::size_t whole = 0;
    while (whole < bounds.size() && bounds[whole] <= cut) ++whole;
    WalReplayResult res;
    const auto got = replayAll(log.substr(0, cut), &res);
    REQUIRE(got.size() == whole);
    for (std::size_t i = 0; i < whole; ++i) CHECK(got[i] == in[i]);
    CHECK(res.valid_bytes == (whole == 0 ? 0 : bounds[whole - 1]));
    CHECK(res.valid_bytes + res.discarded_bytes == cut);
  }
}

TEST_CASE("WAL: flipping any single byte never yields a corrupted record") {
  const std::vector<std::string> in = {"alpha", "bravo", "charlie"};
  std::vector<std::size_t> bounds;
  const std::string log = makeLog(in, &bounds);
  for (std::size_t i = 0; i < log.size(); ++i) {
    std::string bad = log;
    bad[i] = static_cast<char>(bad[i] ^ 0x40);
    WalReplayResult res;
    const auto got = replayAll(bad, &res);
    std::size_t record_of_byte = 0;
    while (bounds[record_of_byte] <= i) ++record_of_byte;
    // Replay stops at the damaged record; the records before it are untouched.
    REQUIRE(got.size() == record_of_byte);
    for (std::size_t r = 0; r < got.size(); ++r) CHECK(got[r] == in[r]);
  }
}

TEST_CASE("WAL: an absurd length field is rejected without allocating") {
  std::string log = makeLog({"x"}, nullptr);
  log[4] = '\xff'; log[5] = '\xff'; log[6] = '\xff'; log[7] = '\xff';
  WalReplayResult res;
  CHECK(replayAll(log, &res).empty());
  CHECK(res.discarded_bytes == log.size());
}
