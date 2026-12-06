#include <ostream>
#include <doctest/doctest.h>

#include <string>

#include "strata/db.hpp"

using namespace strata;

namespace {
std::unique_ptr<DB> openMem() {
  Options o;
  o.in_memory = true;
  std::unique_ptr<DB> db;
  REQUIRE(DB::open("mem", o, &db).isOk());
  return db;
}
}  // namespace

TEST_CASE("put/get/del round trip") {
  auto db = openMem();
  std::string v;
  CHECK(db->get("a", &v).isNotFound());
  CHECK(db->put("a", "1").isOk());
  CHECK(db->get("a", &v).isOk());
  CHECK(v == "1");
  CHECK(db->put("a", "2").isOk());
  CHECK(db->get("a", &v).isOk());
  CHECK(v == "2");
  CHECK(db->del("a").isOk());
  CHECK(db->get("a", &v).isNotFound());
  CHECK(db->del("a").isOk());  // deleting an absent key is fine
}

TEST_CASE("keys and values are arbitrary bytes") {
  auto db = openMem();
  const std::string key("k\0y\xff", 4);
  const std::string val("\0\0\0", 3);
  CHECK(db->put(key, val).isOk());
  std::string out = "junk";
  CHECK(db->get(key, &out).isOk());
  CHECK(out == val);
  CHECK(db->get(std::string("k\0y", 3), &out).isNotFound());
  CHECK(db->put("empty", "").isOk());  // empty values are valid
  CHECK(db->get("empty", &out).isOk());
  CHECK(out.empty());
}

TEST_CASE("size limits are enforced with InvalidArgument") {
  auto db = openMem();
  std::string v;
  CHECK(db->put("", "x").isInvalidArgument());
  CHECK(db->get("", &v).isInvalidArgument());
  CHECK(db->del("").isInvalidArgument());
  CHECK(db->put(std::string(kMaxKeySize, 'k'), "x").isOk());
  CHECK(db->put(std::string(kMaxKeySize + 1, 'k'), "x").isInvalidArgument());
  CHECK(db->put("big", std::string(kMaxValueSize, 'v')).isOk());
  CHECK(db->put("big2", std::string(kMaxValueSize + 1, 'v')).isInvalidArgument());
  CHECK(db->get("big", nullptr).isInvalidArgument());
}

TEST_CASE("open validates its arguments") {
  std::unique_ptr<DB> db;
  Options o;
  o.in_memory = true;
  CHECK(DB::open("", o, &db).isInvalidArgument());
  CHECK(DB::open("x", o, nullptr).isInvalidArgument());
}

TEST_CASE("Status formatting") {
  CHECK(Status::ok().toString() == "OK");
  CHECK(Status::notFound().toString() == "NotFound");
  CHECK(Status::corruption("bad crc").toString() == "Corruption: bad crc");
}
