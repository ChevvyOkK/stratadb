#include <ostream>
#include <doctest/doctest.h>

#include <chrono>
#include <filesystem>
#include <map>
#include <random>
#include <string>
#include <thread>

#include "strata/db.hpp"
#include "strata/env.hpp"

using namespace strata;
namespace fs = std::filesystem;

namespace {

using Model = std::map<std::string, std::string>;

std::unique_ptr<DB> openOn(Env* env, SyncPolicy p = SyncPolicy::Always, const char* path = "db") {
  Options o;
  o.env = env;
  o.sync_policy = p;
  o.sync_interval_ms = 10;
  std::unique_ptr<DB> db;
  Status s = DB::open(path, o, &db);
  REQUIRE_MESSAGE(s.isOk(), s.toString());
  return db;
}

Model dump(DB* db, const std::vector<std::string>& universe) {
  Model m;
  for (const auto& k : universe) {
    std::string v;
    Status s = db->get(k, &v);
    REQUIRE((s.isOk() || s.isNotFound()));
    if (s.isOk()) m[k] = v;
  }
  return m;
}

struct TempDir {
  fs::path path;
  TempDir() {
    std::random_device rd;
    path = fs::temp_directory_path() / ("stratadb-test-" + std::to_string(rd()) + std::to_string(rd()));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
  std::string str() const { return path.generic_string(); }
};

std::string soleLog(MemEnv& env, const char* dir = "db") {
  std::vector<std::string> names;
  REQUIRE(env.listDir(dir, &names).isOk());
  std::string found;
  for (const auto& n : names) {
    if (n.size() > 4 && n.substr(n.size() - 4) == ".log") {
      REQUIRE(found.empty());
      found = std::string(dir) + "/" + n;
    }
  }
  REQUIRE_FALSE(found.empty());
  return found;
}

}  // namespace

TEST_CASE("data survives a clean reopen on the real file system, for every sync policy") {
  for (SyncPolicy p : {SyncPolicy::Always, SyncPolicy::Interval, SyncPolicy::Never}) {
    TempDir dir;
    const std::string path = dir.str() + "/db";
    Options o;
    o.sync_policy = p;
    o.sync_interval_ms = 5;
    {
      std::unique_ptr<DB> db;
      REQUIRE(DB::open(path, o, &db).isOk());
      CHECK(db->put("a", "1").isOk());
      CHECK(db->put("b", "2").isOk());
      CHECK(db->del("a").isOk());
      CHECK(db->put("c", std::string(100000, 'z')).isOk());
    }
    std::unique_ptr<DB> db;
    REQUIRE(DB::open(path, o, &db).isOk());
    std::string v;
    CHECK(db->get("a", &v).isNotFound());
    CHECK(db->get("b", &v).isOk());
    CHECK(v == "2");
    CHECK(db->get("c", &v).isOk());
    CHECK(v.size() == 100000);
  }
}

TEST_CASE("open honours create_if_missing and error_if_exists") {
  MemEnv env;
  Options o;
  o.env = &env;
  o.create_if_missing = false;
  std::unique_ptr<DB> db;
  CHECK(DB::open("db", o, &db).isInvalidArgument());
  o.create_if_missing = true;
  REQUIRE(DB::open("db", o, &db).isOk());
  db.reset();
  o.error_if_exists = true;
  CHECK(DB::open("db", o, &db).isInvalidArgument());
}

TEST_CASE("crash test: WAL truncated at every byte offset recovers a consistent prefix") {
  // Build a history of operations on a reference DB, remembering the log size after each one.
  MemEnv src;
  std::vector<std::string> universe = {"a", "b", "c", "d"};
  struct Op { bool put; std::string k, v; };
  const std::vector<Op> ops = {{true, "a", "1"}, {true, "b", "22"}, {false, "a", ""}, {true, "c", ""},
                               {true, "a", "again"}, {true, "b", std::string(300, 'q')}, {false, "c", ""},
                               {true, "d", "last"}};
  std::vector<std::size_t> sizes;
  std::vector<Model> states;
  Model model;
  std::string log;
  {
    auto db = openOn(&src);
    log = soleLog(src);
    for (const auto& op : ops) {
      if (op.put) { REQUIRE(db->put(op.k, op.v).isOk()); model[op.k] = op.v; }
      else { REQUIRE(db->del(op.k).isOk()); model.erase(op.k); }
      std::string contents;
      REQUIRE(src.fileContents(log, &contents));
      sizes.push_back(contents.size());
      states.push_back(model);
    }
  }
  std::string full;
  REQUIRE(src.fileContents(log, &full));
  REQUIRE(full.size() == sizes.back());

  for (std::size_t cut = 0; cut <= full.size(); ++cut) {
    std::size_t whole = 0;
    while (whole < sizes.size() && sizes[whole] <= cut) ++whole;
    const Model expected = whole == 0 ? Model{} : states[whole - 1];

    MemEnv env;
    env.setFileContents("db/STRATADB", "stratadb format 1\n");
    env.setFileContents("db/000001.log", full.substr(0, cut));
    {
      auto db = openOn(&env);
      REQUIRE(dump(db.get(), universe) == expected);
      REQUIRE(db->put("z", "after-recovery").isOk());  // the recovered DB is writable
    }
    auto db = openOn(&env);  // and a second recovery sees recovered state + the new write
    Model after = expected;
    after["z"] = "after-recovery";
    universe.push_back("z");
    REQUIRE(dump(db.get(), universe) == after);
    universe.pop_back();
  }
}

TEST_CASE("corruption in the middle of the log stops replay at the damaged record") {
  MemEnv env;
  std::string log;
  {
    auto db = openOn(&env);
    log = soleLog(env);
    REQUIRE(db->put("k1", "v1").isOk());
    REQUIRE(db->put("k2", "v2").isOk());
    REQUIRE(db->put("k3", "v3").isOk());
  }
  std::string data;
  REQUIRE(env.fileContents(log, &data));
  data[data.size() / 2] = static_cast<char>(data[data.size() / 2] ^ 0xff);  // inside the 2nd record
  env.setFileContents(log, data);
  auto db = openOn(&env);
  std::string v;
  CHECK(db->get("k1", &v).isOk());
  CHECK(db->get("k2", &v).isNotFound());
  CHECK(db->get("k3", &v).isNotFound());  // prefix semantics: nothing after the damage is trusted
}

TEST_CASE("fsync policy decides what a power loss costs") {
  SUBCASE("Always: every acknowledged write survives") {
    MemEnv env;
    auto db = openOn(&env, SyncPolicy::Always);
    for (int i = 0; i < 20; ++i) REQUIRE(db->put("k" + std::to_string(i), "v").isOk());
    env.simulateCrash();
    db.reset();
    auto re = openOn(&env);
    std::string v;
    for (int i = 0; i < 20; ++i) CHECK(re->get("k" + std::to_string(i), &v).isOk());
  }
  SUBCASE("Never: the unsynced tail is lost, but recovery is still consistent") {
    MemEnv env;
    auto db = openOn(&env, SyncPolicy::Never);
    for (int i = 0; i < 20; ++i) REQUIRE(db->put("k" + std::to_string(i), "v").isOk());
    env.simulateCrash();
    db.reset();
    auto re = openOn(&env);
    std::string v;
    for (int i = 0; i < 20; ++i) CHECK(re->get("k" + std::to_string(i), &v).isNotFound());
  }
  SUBCASE("Interval: durable once the interval has elapsed") {
    MemEnv env;
    auto db = openOn(&env, SyncPolicy::Interval);
    REQUIRE(db->put("k", "v").isOk());
    std::this_thread::sleep_for(std::chrono::milliseconds(300));  // interval is 10 ms
    env.simulateCrash();
    db.reset();
    auto re = openOn(&env);
    std::string v;
    CHECK(re->get("k", &v).isOk());
  }
}
