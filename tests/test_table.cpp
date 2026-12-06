#include <ostream>
#include <doctest/doctest.h>

#include <map>
#include <string>

#include "memtable.hpp"
#include "table.hpp"

using namespace strata;

namespace {

std::string keyOf(int i) {
  char b[16];
  std::snprintf(b, sizeof b, "key%05d", i);
  return b;
}

struct Built {
  MemEnv env;
  std::map<std::string, MemEntry> model;
};

// Every 7th key is a tombstone; blocks are tiny so the table has many of them.
void build(Built* b, int n, std::size_t block_size = 128) {
  std::unique_ptr<WritableFile> f;
  REQUIRE(b->env.newWritableFile("t.sst", false, &f).isOk());
  TableBuilder tb(std::move(f), block_size, 10);
  for (int i = 0; i < n; ++i) {
    const bool del = i % 7 == 3;
    MemEntry e{del ? ValueType::Deletion : ValueType::Value, del ? "" : "value-" + std::to_string(i)};
    REQUIRE(tb.add(e.type, keyOf(i), e.value).isOk());
    b->model[keyOf(i)] = e;
  }
  REQUIRE(tb.finish().isOk());
}

}  // namespace

TEST_CASE("table: point lookups, tombstones and absent keys") {
  Built b;
  build(&b, 500);
  std::shared_ptr<Table> t;
  REQUIRE(Table::open(&b.env, "t.sst", 1, &t).isOk());
  CHECK(t->numEntries() == 500);
  CHECK(t->index().size() > 10);  // really multi-block
  for (int i = 0; i < 500; ++i) {
    LookupState st;
    std::string v;
    REQUIRE(t->get(keyOf(i), &st, &v).isOk());
    if (i % 7 == 3) {
      CHECK(st == LookupState::Deleted);
    } else {
      CHECK(st == LookupState::Found);
      CHECK(v == "value-" + std::to_string(i));
    }
  }
  for (const char* k : {"", "a", "key", "key00000x", "key99999", "zzz"}) {
    LookupState st;
    std::string v;
    REQUIRE(t->get(k, &st, &v).isOk());
    CHECK(st == LookupState::Absent);
  }
}

TEST_CASE("table: iterator scans in order and seek lands on the first key >= target") {
  Built b;
  build(&b, 300);
  std::shared_ptr<Table> t;
  REQUIRE(Table::open(&b.env, "t.sst", 1, &t).isOk());
  auto it = t->newIterator();
  int n = 0;
  for (it->seekToFirst(); it->valid(); it->next(), ++n) CHECK(it->key() == keyOf(n));
  CHECK(n == 300);
  CHECK(it->status().isOk());
  it->seek("key00100");
  REQUIRE(it->valid());
  CHECK(it->key() == "key00100");
  it->seek("key00100a");  // between two keys
  REQUIRE(it->valid());
  CHECK(it->key() == "key00101");
  it->seek("");
  REQUIRE(it->valid());
  CHECK(it->key() == "key00000");
  it->seek("zzz");
  CHECK_FALSE(it->valid());
}

TEST_CASE("table: a flipped byte anywhere is detected or harmless, never a wrong value") {
  Built b;
  build(&b, 40, 64);
  std::string good;
  REQUIRE(b.env.fileContents("t.sst", &good));
  for (std::size_t i = 0; i < good.size(); ++i) {
    std::string bad = good;
    bad[i] = static_cast<char>(bad[i] ^ 0x21);
    MemEnv env;
    env.setFileContents("t.sst", bad);
    std::shared_ptr<Table> t;
    if (!Table::open(&env, "t.sst", 1, &t).isOk()) continue;  // caught at open
    for (const auto& [k, e] : b.model) {
      LookupState st;
      std::string v;
      Status s = t->get(k, &st, &v);
      if (!s.isOk()) {
        CHECK(s.isCorruption());
        continue;
      }
      REQUIRE((st == LookupState::Deleted) == (e.type == ValueType::Deletion));
      if (st == LookupState::Found) REQUIRE(v == e.value);
    }
  }
}

TEST_CASE("table: every truncation of the file is rejected at open") {
  Built b;
  build(&b, 40, 64);
  std::string good;
  REQUIRE(b.env.fileContents("t.sst", &good));
  for (std::size_t cut = 0; cut < good.size(); ++cut) {
    MemEnv env;
    env.setFileContents("t.sst", good.substr(0, cut));
    std::shared_ptr<Table> t;
    REQUIRE_FALSE(Table::open(&env, "t.sst", 1, &t).isOk());
  }
}

TEST_CASE("table: builder rejects out-of-order keys") {
  MemEnv env;
  std::unique_ptr<WritableFile> f;
  REQUIRE(env.newWritableFile("t.sst", false, &f).isOk());
  TableBuilder tb(std::move(f), 4096, 10);
  REQUIRE(tb.add(ValueType::Value, "b", "1").isOk());
  CHECK_FALSE(tb.add(ValueType::Value, "a", "1").isOk());
  CHECK_FALSE(tb.add(ValueType::Value, "b", "1").isOk());
}
