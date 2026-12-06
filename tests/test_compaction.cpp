#include <ostream>
#include <doctest/doctest.h>

#include <map>
#include <random>
#include <string>

#include "crc32c.hpp"
#include "fault_env.hpp"
#include "manifest.hpp"
#include "strata/db.hpp"
#include "strata/env.hpp"

using namespace strata;

namespace {

Options opts(Env* env, unsigned trigger, std::size_t memtable = 1 << 20) {
  Options o;
  o.env = env;
  o.sync_policy = SyncPolicy::Always;
  o.memtable_bytes = memtable;
  o.block_size = 128;
  o.compaction_trigger = trigger;
  return o;
}

std::unique_ptr<DB> open(const Options& o, Status* st = nullptr) {
  std::unique_ptr<DB> db;
  Status s = DB::open("db", o, &db);
  if (st) *st = s; else REQUIRE_MESSAGE(s.isOk(), s.toString());
  return db;
}

std::string prop(DB* db, const char* name) {
  std::string v;
  REQUIRE(db->getProperty(name, &v));
  return v;
}

int countFiles(MemEnv& env, const std::string& ext) {
  std::vector<std::string> names;
  REQUIRE(env.listDir("db", &names).isOk());
  int n = 0;
  for (const auto& f : names) n += f.size() > ext.size() && f.substr(f.size() - ext.size()) == ext;
  return n;
}

using Model = std::map<std::string, std::string>;

Model scan(DB* db) {
  Model m;
  auto it = db->newIterator();
  for (it->seekToFirst(); it->valid(); it->next()) m[std::string(it->key())] = std::string(it->value());
  REQUIRE(it->status().isOk());
  return m;
}

}  // namespace

TEST_CASE("manifest: round trip, and any damage is detected") {
  ManifestData m;
  m.next_file = 77;
  m.log_number = 70;
  m.tables = {{75, 0}, {72, 1}, {5, 3}};
  const std::string enc = encodeManifest(m);
  ManifestData back;
  REQUIRE(decodeManifest(enc, &back).isOk());
  CHECK(back.next_file == 77);
  CHECK(back.log_number == 70);
  REQUIRE(back.tables.size() == 3);
  CHECK(back.tables[2].number == 5);
  CHECK(back.tables[2].tier == 3);
  for (std::size_t i = 0; i < enc.size(); ++i) {
    std::string bad = enc;
    bad[i] = static_cast<char>(bad[i] ^ 0x10);
    CHECK_FALSE(decodeManifest(bad, &back).isOk());
  }
  for (std::size_t cut = 0; cut < enc.size(); ++cut) CHECK_FALSE(decodeManifest(enc.substr(0, cut), &back).isOk());
}

TEST_CASE("compaction: equal-tier neighbours merge into the next tier") {
  MemEnv env;
  auto db = open(opts(&env, 3));
  int n = 0;
  auto flushOne = [&] {
    REQUIRE(db->put("k" + std::to_string(n), "v").isOk());
    ++n;
    REQUIRE(db->flush().isOk());
  };
  flushOne(); flushOne();
  CHECK(prop(db.get(), "strata.tiers") == "0,0");
  flushOne();  // third tier-0 table triggers a merge
  CHECK(prop(db.get(), "strata.tiers") == "1");
  CHECK(prop(db.get(), "strata.num-compactions") == "1");
  for (int i = 0; i < 6; ++i) flushOne();  // two more merges -> three tier-1 tables -> one tier-2
  CHECK(prop(db.get(), "strata.tiers") == "2");
  CHECK(prop(db.get(), "strata.num-compactions") == "4");
  std::string v;
  for (int i = 0; i < n; ++i) CHECK(db->get("k" + std::to_string(i), &v).isOk());
  CHECK(countFiles(env, ".sst") == 1);  // inputs were deleted
}

TEST_CASE("compaction: tombstones are dropped only when nothing older can be resurrected") {
  SUBCASE("bottom run: everything deleted leaves no table at all") {
    MemEnv env;
    auto db = open(opts(&env, 2));
    for (int i = 0; i < 50; ++i) REQUIRE(db->put("k" + std::to_string(i), "v").isOk());
    REQUIRE(db->flush().isOk());
    for (int i = 0; i < 50; ++i) REQUIRE(db->del("k" + std::to_string(i)).isOk());
    REQUIRE(db->flush().isOk());  // merges with the first table; it is the bottom
    CHECK(prop(db.get(), "strata.num-tables") == "0");
    CHECK(countFiles(env, ".sst") == 0);
    std::string v;
    CHECK(db->get("k7", &v).isNotFound());
  }
  SUBCASE("run above older tables: the tombstone is kept") {
    MemEnv env;
    auto db = open(opts(&env, 3));
    for (int t = 0; t < 3; ++t) {  // tier-1 table ABC holds "x"
      REQUIRE(db->put(t == 0 ? "x" : "other" + std::to_string(t), "v").isOk());
      REQUIRE(db->flush().isOk());
    }
    CHECK(prop(db.get(), "strata.tiers") == "1");
    REQUIRE(db->del("x").isOk());
    REQUIRE(db->flush().isOk());
    REQUIRE(db->put("e", "v").isOk());
    REQUIRE(db->flush().isOk());
    REQUIRE(db->put("f", "v").isOk());
    REQUIRE(db->flush().isOk());  // D,E,F merge into a second tier-1 table, above ABC
    CHECK(prop(db.get(), "strata.tiers") == "1,1");
    CHECK(prop(db.get(), "strata.table-entries") == "6");  // ABC: 3 values; DEF: tombstone + 2 values
    std::string v;
    CHECK(db->get("x", &v).isNotFound());  // the kept tombstone still hides ABC's value
  }
}

TEST_CASE("compaction: readers keep their tables alive; files go when the last reader does") {
  MemEnv env;
  auto db = open(opts(&env, 2));
  REQUIRE(db->put("a", "1").isOk());
  REQUIRE(db->flush().isOk());
  auto it = db->newIterator();
  REQUIRE(db->put("b", "2").isOk());
  REQUIRE(db->flush().isOk());  // compacts table 1 away while `it` still reads it
  CHECK(prop(db.get(), "strata.num-compactions") == "1");
  CHECK(countFiles(env, ".sst") == 2);  // old input still on disk for the iterator
  it->seekToFirst();
  REQUIRE(it->valid());
  CHECK(it->key() == "a");
  it->next();
  CHECK_FALSE(it->valid());
  it.reset();
  CHECK(countFiles(env, ".sst") == 1);
}

TEST_CASE("recovery: unlisted tables and logs already covered by the MANIFEST are ignored and deleted") {
  MemEnv env;
  std::string stale_name, stale_data;
  {
    auto db = open(opts(&env, 0));
    REQUIRE(db->put("a", "old").isOk());
    std::vector<std::string> names;
    REQUIRE(env.listDir("db", &names).isOk());
    for (const auto& n : names) if (n.size() > 4 && n.substr(n.size() - 4) == ".log") stale_name = "db/" + n;
    REQUIRE(env.fileContents(stale_name, &stale_data));
    REQUIRE(db->flush().isOk());
    REQUIRE(db->put("a", "new").isOk());
    REQUIRE(db->flush().isOk());
  }
  env.setFileContents(stale_name, stale_data);  // resurrect a log whose data is already in a table
  env.setFileContents("db/000500.sst", "not a table");  // orphan from a crashed flush
  auto db = open(opts(&env, 0));
  std::string v;
  REQUIRE(db->get("a", &v).isOk());
  CHECK(v == "new");  // without the MANIFEST's log_number the stale log would shadow it with "old"
  CHECK_FALSE(env.fileExists(stale_name));
  CHECK_FALSE(env.fileExists("db/000500.sst"));
}

TEST_CASE("recovery: a damaged MANIFEST or a missing listed table is reported, not ignored") {
  MemEnv env;
  {
    auto db = open(opts(&env, 0));
    REQUIRE(db->put("a", "1").isOk());
    REQUIRE(db->flush().isOk());
  }
  std::string m;
  REQUIRE(env.fileContents("db/MANIFEST", &m));
  std::string bad = m;
  bad[10] = static_cast<char>(bad[10] ^ 1);
  env.setFileContents("db/MANIFEST", bad);
  Status s;
  open(opts(&env, 0), &s);
  CHECK(s.isCorruption());
  env.setFileContents("db/MANIFEST", m);
  std::vector<std::string> names;
  REQUIRE(env.listDir("db", &names).isOk());
  for (const auto& n : names) if (n.size() > 4 && n.substr(n.size() - 4) == ".sst") REQUIRE(env.removeFile("db/" + n).isOk());
  open(opts(&env, 0), &s);
  CHECK(s.isCorruption());
}

TEST_CASE("crash test: a crash at every mutating file operation of a flush/compaction workload loses nothing acknowledged") {
  struct Op { bool del; std::string k, v; };
  std::vector<Op> ops;
  std::mt19937 rng(2024);
  for (int i = 0; i < 160; ++i) {
    const std::string k = "key" + std::to_string(rng() % 30);
    ops.push_back({rng() % 4 == 0, k, "value-" + std::to_string(i) + std::string(rng() % 20, 'x')});
  }
  std::vector<std::string> universe;
  for (int i = 0; i < 30; ++i) universe.push_back("key" + std::to_string(i));

  auto runWorkload = [&](long limit, Model* acked, Model* maybe, long* total, bool* completed) {
    MemEnv mem;
    {
      FaultEnv fenv(&mem, limit);
      Options o = opts(&fenv, 2, 500);
      Status st;
      auto db = open(o, &st);
      *completed = false;
      if (st.isOk()) {
        *completed = true;
        for (const auto& op : ops) {
          Status s = op.del ? db->del(op.k) : db->put(op.k, op.v);
          Model next = *acked;
          if (op.del) next.erase(op.k); else next[op.k] = op.v;
          if (!s.isOk()) {  // the in-flight operation may or may not have become durable
            *maybe = next;
            *completed = false;
            break;
          }
          *acked = next;
          *maybe = next;
        }
      }
      *total = fenv.ops();
    }
    mem.simulateCrash();
    // Recover with a healthy Env.
    auto db = open(opts(&mem, 2, 500));
    const Model got = scan(db.get());
    REQUIRE((got == *acked || got == *maybe));
    std::string v;
    for (const auto& k : universe) {  // point reads agree with the scan
      Status s = db->get(k, &v);
      REQUIRE(((s.isOk() && got.count(k) && got.at(k) == v) || (s.isNotFound() && !got.count(k))));
    }
    REQUIRE(db->put("after", "crash").isOk());  // and the recovered DB keeps working
    db.reset();
    auto again = open(opts(&mem, 2, 500));
    REQUIRE(again->get("after", &v).isOk());
  };

  Model a, m;
  long total = 0;
  bool done = false;
  runWorkload(-1, &a, &m, &total, &done);  // dry run: no crash, count the operations
  REQUIRE(done);
  REQUIRE(a == m);
  CHECK(total > 400);
  int points = 0;
  for (long limit = 0; limit < total; ++limit, ++points) {
    Model acked, maybe;
    long t;
    bool completed;
    runWorkload(limit, &acked, &maybe, &t, &completed);
  }
  CHECK(points == total);
  MESSAGE("crash points explored: " << points);
}
