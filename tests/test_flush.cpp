#include <ostream>
#include <doctest/doctest.h>

#include <map>
#include <random>
#include <string>

#include "strata/db.hpp"
#include "strata/env.hpp"

using namespace strata;

namespace {

Options smallOpts(Env* env) {
  Options o;
  o.env = env;
  o.sync_policy = SyncPolicy::Never;
  o.memtable_bytes = 2048;
  o.block_size = 256;
  return o;
}

std::unique_ptr<DB> open(const Options& o) {
  std::unique_ptr<DB> db;
  Status s = DB::open("db", o, &db);
  REQUIRE_MESSAGE(s.isOk(), s.toString());
  return db;
}

std::string prop(DB* db, const char* name) {
  std::string v;
  REQUIRE(db->getProperty(name, &v));
  return v;
}

}  // namespace

TEST_CASE("flush writes an SSTable and reads still see every key") {
  MemEnv env;
  Options o = smallOpts(&env);
  o.memtable_bytes = 1 << 20;  // only explicit flushes
  auto db = open(o);
  for (int i = 0; i < 50; ++i) REQUIRE(db->put("k" + std::to_string(i), "v" + std::to_string(i)).isOk());
  CHECK(prop(db.get(), "strata.num-tables") == "0");
  REQUIRE(db->flush().isOk());
  CHECK(prop(db.get(), "strata.num-tables") == "1");
  CHECK(prop(db.get(), "strata.memtable-bytes") == "0");
  std::string v;
  for (int i = 0; i < 50; ++i) {
    REQUIRE(db->get("k" + std::to_string(i), &v).isOk());
    CHECK(v == "v" + std::to_string(i));
  }
}

TEST_CASE("reads go memtable first, then SSTables newest first; tombstones shadow older tables") {
  MemEnv env;
  Options o = smallOpts(&env);
  o.memtable_bytes = 1 << 20;
  auto db = open(o);
  std::string v;
  REQUIRE(db->put("a", "old").isOk());
  REQUIRE(db->put("b", "b-old").isOk());
  REQUIRE(db->put("c", "c-old").isOk());
  REQUIRE(db->flush().isOk());  // table 1
  REQUIRE(db->put("a", "mid").isOk());
  REQUIRE(db->del("b").isOk());
  REQUIRE(db->flush().isOk());  // table 2: overwrite + tombstone
  REQUIRE(db->put("a", "new").isOk());  // memtable
  CHECK(prop(db.get(), "strata.num-tables") == "2");
  REQUIRE(db->get("a", &v).isOk());
  CHECK(v == "new");
  CHECK(db->get("b", &v).isNotFound());  // tombstone in table 2 hides table 1
  REQUIRE(db->get("c", &v).isOk());
  CHECK(v == "c-old");
  REQUIRE(db->put("b", "again").isOk());  // memtable value beats the tombstone
  REQUIRE(db->get("b", &v).isOk());
  CHECK(v == "again");
  REQUIRE(db->del("c").isOk());  // memtable tombstone hides table 1
  CHECK(db->get("c", &v).isNotFound());
}

TEST_CASE("automatic flush when the memtable fills up, and everything survives a reopen") {
  MemEnv env;
  std::map<std::string, std::string> model;
  std::mt19937 rng(42);
  {
    auto db = open(smallOpts(&env));
    for (int i = 0; i < 2000; ++i) {
      const std::string k = "key" + std::to_string(rng() % 300);
      if (rng() % 5 == 0) {
        REQUIRE(db->del(k).isOk());
        model.erase(k);
      } else {
        const std::string v = "value-" + std::to_string(i);
        REQUIRE(db->put(k, v).isOk());
        model[k] = v;
      }
    }
    CHECK(std::stoi(prop(db.get(), "strata.num-flushes")) > 5);
  }
  auto db = open(smallOpts(&env));
  std::string v;
  for (int i = 0; i < 300; ++i) {
    const std::string k = "key" + std::to_string(i);
    auto it = model.find(k);
    Status s = db->get(k, &v);
    if (it == model.end()) {
      CHECK(s.isNotFound());
    } else {
      REQUIRE(s.isOk());
      CHECK(v == it->second);
    }
  }
}

TEST_CASE("stale log next to its table is replayed without changing the answers") {
  MemEnv env;
  std::string log_name, log_data;
  {
    auto db = open(smallOpts(&env));
    REQUIRE(db->put("a", "1").isOk());
    REQUIRE(db->put("b", "2").isOk());
    REQUIRE(db->del("a").isOk());
    std::vector<std::string> names;
    REQUIRE(env.listDir("db", &names).isOk());
    for (const auto& n : names) {
      if (n.size() > 4 && n.substr(n.size() - 4) == ".log") log_name = "db/" + n;
    }
    REQUIRE(env.fileContents(log_name, &log_data));
    REQUIRE(db->flush().isOk());  // table written, old log deleted
  }
  env.setFileContents(log_name, log_data);  // as if the crash happened before the delete
  auto db = open(smallOpts(&env));
  std::string v;
  CHECK(db->get("a", &v).isNotFound());
  REQUIRE(db->get("b", &v).isOk());
  CHECK(v == "2");
}

TEST_CASE("an unfinished .tmp table is ignored and removed at open") {
  MemEnv env;
  {
    auto db = open(smallOpts(&env));
    REQUIRE(db->put("a", "1").isOk());
  }
  env.setFileContents("db/000099.tmp", "garbage");
  auto db = open(smallOpts(&env));
  CHECK_FALSE(env.fileExists("db/000099.tmp"));
  std::string v;
  CHECK(db->get("a", &v).isOk());
}
