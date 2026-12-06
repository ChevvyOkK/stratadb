#include <ostream>
#include <doctest/doctest.h>

#include <iostream>
#include <map>
#include <random>
#include <string>

#include "bloom.hpp"
#include "strata/db.hpp"
#include "strata/env.hpp"

using namespace strata;

namespace {

std::vector<std::uint64_t> hashes(const std::string& prefix, int n) {
  std::vector<std::uint64_t> h;
  for (int i = 0; i < n; ++i) h.push_back(BloomFilter::hashKey(prefix + std::to_string(i)));
  return h;
}

std::unique_ptr<DB> openDb(Env* env, int bloom_bits = 10, std::size_t memtable = 1 << 20, unsigned trigger = 4) {
  Options o;
  o.env = env;
  o.sync_policy = SyncPolicy::Never;
  o.memtable_bytes = memtable;
  o.block_size = 256;
  o.bloom_bits_per_key = bloom_bits;
  o.compaction_trigger = trigger;
  std::unique_ptr<DB> db;
  Status s = DB::open("db", o, &db);
  REQUIRE_MESSAGE(s.isOk(), s.toString());
  return db;
}

std::map<std::string, std::string> scan(DB* db) {
  std::map<std::string, std::string> out;
  auto it = db->newIterator();
  std::string prev;
  for (it->seekToFirst(); it->valid(); it->next()) {
    const std::string k(it->key());
    REQUIRE((out.empty() || prev < k));  // strictly ascending
    out[k] = std::string(it->value());
    prev = k;
  }
  REQUIRE(it->status().isOk());
  return out;
}

}  // namespace

TEST_CASE("bloom: no false negatives, and the measured false-positive rate is near theory") {
  const int n = 20000, probes = 200000;
  const std::string data = BloomFilter::build(hashes("present-", n), 10);
  auto bf = BloomFilter::parse(data);
  REQUIRE(bf);
  for (int i = 0; i < n; ++i) REQUIRE(bf->mayContain("present-" + std::to_string(i)));
  int fp = 0;
  for (int i = 0; i < probes; ++i) fp += bf->mayContain("absent-" + std::to_string(i)) ? 1 : 0;
  const double rate = static_cast<double>(fp) / probes;
  std::cout << "[bloom] 10 bits/key, " << n << " keys, " << probes << " absent probes: " << fp
            << " false positives = " << rate * 100 << "%  (theory ~0.8%)\n";
  CHECK(rate < 0.02);
  CHECK(rate > 0.001);  // sanity: a filter that never answers "maybe" for absent keys would be suspicious
}

TEST_CASE("bloom: fewer bits per key means more false positives") {
  auto rateFor = [](int bits) {
    auto bf = BloomFilter::parse(BloomFilter::build(hashes("p", 5000), bits));
    int fp = 0;
    for (int i = 0; i < 50000; ++i) fp += bf->mayContain("a" + std::to_string(i)) ? 1 : 0;
    return fp / 50000.0;
  };
  CHECK(rateFor(4) > rateFor(10));
  CHECK(rateFor(10) > rateFor(16));
}

TEST_CASE("bloom: malformed filter blocks are rejected") {
  CHECK_FALSE(BloomFilter::parse(""));
  CHECK_FALSE(BloomFilter::parse("x"));
  CHECK_FALSE(BloomFilter::parse(std::string(9, '\0')));  // 0 probes
  CHECK_FALSE(BloomFilter::parse(std::string(8, '\0') + std::string(1, '\x7f')));  // 127 probes
}

TEST_CASE("bloom filters spare lookups of missing keys; disabling them changes no answers") {
  for (int bits : {10, 0}) {
    MemEnv env;
    auto db = openDb(&env, bits, 1 << 20, 0);  // no compaction: keep 4 separate tables
    for (int t = 0; t < 4; ++t) {
      for (int i = 0; i < 200; ++i) REQUIRE(db->put("t" + std::to_string(t) + "-" + std::to_string(i), "v").isOk());
      REQUIRE(db->flush().isOk());
    }
    std::string v;
    for (int i = 0; i < 1000; ++i) CHECK(db->get("missing-" + std::to_string(i), &v).isNotFound());
    std::string neg;
    REQUIRE(db->getProperty("strata.bloom-negatives", &neg));
    for (int i = 0; i < 200; ++i) REQUIRE(db->get("t2-" + std::to_string(i), &v).isOk());
    if (bits == 0) {
      CHECK(neg == "0");
    } else {
      std::cout << "[bloom] 4 tables, 1000 missing-key gets: " << neg << " of 4000 table probes skipped by filters\n";
      CHECK(std::stoi(neg) > 3800);  // ~99% of 4000 table probes avoided
    }
  }
}

TEST_CASE("iterator: ordered scan hides tombstones and overwritten versions across memtable and tables") {
  MemEnv env;
  auto db = openDb(&env);
  REQUIRE(db->put("a", "1").isOk());
  REQUIRE(db->put("b", "1").isOk());
  REQUIRE(db->put("c", "1").isOk());
  REQUIRE(db->flush().isOk());
  REQUIRE(db->put("b", "2").isOk());
  REQUIRE(db->del("c").isOk());
  REQUIRE(db->put("d", "1").isOk());
  REQUIRE(db->flush().isOk());
  REQUIRE(db->del("a").isOk());  // memtable tombstone over a table value
  REQUIRE(db->put("e", "1").isOk());
  const std::map<std::string, std::string> expected = {{"b", "2"}, {"d", "1"}, {"e", "1"}};
  CHECK(scan(db.get()) == expected);
}

TEST_CASE("iterator: seek, empty database, past-the-end") {
  MemEnv env;
  auto db = openDb(&env);
  auto it = db->newIterator();
  it->seekToFirst();
  CHECK_FALSE(it->valid());
  for (const char* k : {"b", "d", "f"}) REQUIRE(db->put(k, k).isOk());
  REQUIRE(db->flush().isOk());
  REQUIRE(db->put("c", "c").isOk());
  it = db->newIterator();
  it->seek("a");
  REQUIRE(it->valid());
  CHECK(it->key() == "b");
  it->seek("c");
  CHECK(it->key() == "c");
  it->seek("cc");
  CHECK(it->key() == "d");
  it->seek("g");
  CHECK_FALSE(it->valid());
  it->seek("f");
  REQUIRE(it->valid());
  it->next();
  CHECK_FALSE(it->valid());
}

TEST_CASE("iterator: reads a snapshot; later writes and flushes are invisible") {
  MemEnv env;
  auto db = openDb(&env);
  REQUIRE(db->put("a", "1").isOk());
  REQUIRE(db->flush().isOk());
  REQUIRE(db->put("b", "1").isOk());
  auto it = db->newIterator();
  REQUIRE(db->put("a", "changed").isOk());
  REQUIRE(db->del("b").isOk());
  REQUIRE(db->put("c", "new").isOk());
  REQUIRE(db->flush().isOk());
  std::map<std::string, std::string> seen;
  for (it->seekToFirst(); it->valid(); it->next()) seen[std::string(it->key())] = std::string(it->value());
  const std::map<std::string, std::string> expected = {{"a", "1"}, {"b", "1"}};
  CHECK(seen == expected);
}

TEST_CASE("model check: random operations with flushes agree with std::map, for get and full scans") {
  MemEnv env;
  auto db = openDb(&env, 10, 1500);  // tiny memtable: many tables
  std::map<std::string, std::string> model;
  std::mt19937 rng(7);
  for (int step = 0; step < 4000; ++step) {
    const std::string k = "k" + std::to_string(rng() % 400);
    switch (rng() % 4) {
      case 0: REQUIRE(db->del(k).isOk()); model.erase(k); break;
      default: {
        const std::string v = "v" + std::to_string(step);
        REQUIRE(db->put(k, v).isOk());
        model[k] = v;
      }
    }
    if (step % 500 == 499) REQUIRE(scan(db.get()) == model);
  }
  CHECK(scan(db.get()) == model);
  std::string v;
  for (int i = 0; i < 400; ++i) {
    const std::string k = "k" + std::to_string(i);
    Status s = db->get(k, &v);
    if (model.count(k)) { REQUIRE(s.isOk()); CHECK(v == model[k]); } else { CHECK(s.isNotFound()); }
  }
  auto it = db->newIterator();  // seek agrees with lower_bound
  for (int i = 0; i < 200; ++i) {
    const std::string target = "k" + std::to_string(rng() % 500);
    it->seek(target);
    auto lb = model.lower_bound(target);
    if (lb == model.end()) CHECK_FALSE(it->valid());
    else { REQUIRE(it->valid()); CHECK(it->key() == lb->first); }
  }
}
