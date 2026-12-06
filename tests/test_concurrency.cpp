#include <ostream>
#include <doctest/doctest.h>

#include <atomic>
#include <string>
#include <thread>
#include <vector>

#include "strata/db.hpp"
#include "strata/env.hpp"

using namespace strata;

namespace {

std::unique_ptr<DB> openStress(Env* env, const char* path = "db") {
  Options o;
  o.env = env;
  o.sync_policy = SyncPolicy::Never;
  o.memtable_bytes = 4096;  // flush and compact constantly while the readers run
  o.block_size = 256;
  o.compaction_trigger = 3;
  std::unique_ptr<DB> db;
  Status s = DB::open(path, o, &db);
  REQUIRE_MESSAGE(s.isOk(), s.toString());
  return db;
}

long parse(const std::string& v) { return std::stol(v); }

}  // namespace

// The single writer repeatedly writes version `r` to "x" and then to "y", plus filler keys that
// force flushes and compactions. Invariants every reader must observe:
//  * reads of one key never go back in time (monotonic reads);
//  * get("y") followed by get("x") satisfies x >= y (x is always written first);
//  * a snapshot iterator sees x - y in {0, 1}.
TEST_CASE("stress: concurrent readers and iterators against one writer with flushes and compactions") {
  MemEnv env;
  auto db = openStress(&env);
  constexpr long kRounds = 6000;
  std::atomic<bool> done{false};
  std::atomic<long> violations{0};
  std::atomic<long> reads{0};

  auto reader = [&](int id) {
    long last_x = -1, last_y = -1;
    long iter_count = 0;
    while (!done.load()) {
      std::string vy, vx;
      Status sy = db->get("y", &vy);
      Status sx = db->get("x", &vx);
      if (sy.isOk() && !sx.isOk()) ++violations;  // y exists, so x must too
      if (sx.isOk()) {
        const long x = parse(vx);
        if (x < last_x) ++violations;
        last_x = x;
        if (sy.isOk() && x < parse(vy)) ++violations;
      }
      if (sy.isOk()) {
        const long y = parse(vy);
        if (y < last_y) ++violations;
        last_y = y;
      }
      if ((++iter_count + id) % 5 == 0) {
        auto it = db->newIterator();
        long ix = -1, iy = -1;
        std::string prev;
        for (it->seekToFirst(); it->valid(); it->next()) {
          const std::string k(it->key());
          if (!prev.empty() && !(prev < k)) ++violations;
          prev = k;
          if (k == "x") ix = parse(std::string(it->value()));
          if (k == "y") iy = parse(std::string(it->value()));
        }
        if (!it->status().isOk()) ++violations;
        if (ix >= 0 && (ix - iy > 1 || ix < iy)) ++violations;
        if (ix < 0 && iy >= 0) ++violations;
      }
      ++reads;
    }
  };

  std::vector<std::thread> readers;
  for (int i = 0; i < 4; ++i) readers.emplace_back(reader, i);
  for (long r = 0; r < kRounds; ++r) {
    REQUIRE(db->put("x", std::to_string(r)).isOk());
    REQUIRE(db->put("y", std::to_string(r)).isOk());
    REQUIRE(db->put("filler" + std::to_string(r % 200), std::string(40, 'f')).isOk());
    if (r % 7 == 0) REQUIRE(db->del("filler" + std::to_string((r + 100) % 200)).isOk());
  }
  done = true;
  for (auto& t : readers) t.join();
  CHECK(violations.load() == 0);
  CHECK(reads.load() > 0);
  std::string v;
  REQUIRE(db->get("x", &v).isOk());
  CHECK(v == std::to_string(kRounds - 1));
  std::string flushes;
  REQUIRE(db->getProperty("strata.num-flushes", &flushes));
  CHECK(std::stol(flushes) > 20);
  MESSAGE("readers performed " << reads.load() << " read rounds during " << flushes << " flushes");
}

TEST_CASE("stress: several writer threads are serialized and none of their writes is lost") {
  MemEnv env;
  auto db = openStress(&env);
  constexpr int kThreads = 4, kPer = 1500;
  std::vector<std::thread> ts;
  for (int t = 0; t < kThreads; ++t) {
    ts.emplace_back([&, t] {
      for (int i = 0; i < kPer; ++i) {
        const Status s = db->put("t" + std::to_string(t) + "-" + std::to_string(i), std::to_string(i));
        if (!s.isOk()) std::abort();
      }
    });
  }
  for (auto& t : ts) t.join();
  std::string v;
  for (int t = 0; t < kThreads; ++t) {
    for (int i = 0; i < kPer; ++i) {
      REQUIRE(db->get("t" + std::to_string(t) + "-" + std::to_string(i), &v).isOk());
      REQUIRE(v == std::to_string(i));
    }
  }
  db.reset();
  auto again = openStress(&env);  // everything also survives a reopen
  for (int t = 0; t < kThreads; ++t) REQUIRE(again->get("t" + std::to_string(t) + "-" + std::to_string(kPer - 1), &v).isOk());
}

TEST_CASE("stress: the Interval fsync thread coexists with writers and readers") {
  MemEnv env;
  Options o;
  o.env = &env;
  o.sync_policy = SyncPolicy::Interval;
  o.sync_interval_ms = 1;
  o.memtable_bytes = 8192;
  std::unique_ptr<DB> db;
  REQUIRE(DB::open("db", o, &db).isOk());
  std::atomic<bool> done{false};
  std::thread reader([&] {
    std::string v;
    while (!done.load()) (void)db->get("k5", &v);
  });
  for (int i = 0; i < 3000; ++i) REQUIRE(db->put("k" + std::to_string(i % 50), std::to_string(i)).isOk());
  done = true;
  reader.join();
}
