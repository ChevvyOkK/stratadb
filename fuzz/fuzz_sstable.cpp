// libFuzzer target: opening and reading an SSTable made of arbitrary bytes.
// A damaged file must be rejected or read without crashing; it must never hang or over-allocate.
#include <cstddef>
#include <cstdint>
#include <string>

#include "strata/env.hpp"
#include "table.hpp"

using namespace strata;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
  MemEnv env;
  env.setFileContents("t.sst", std::string(reinterpret_cast<const char*>(data), size));
  std::shared_ptr<Table> t;
  if (!Table::open(&env, "t.sst", 1, &t).isOk()) return 0;

  auto it = t->newIterator();
  std::size_t steps = 0;
  for (it->seekToFirst(); it->valid() && steps < 100000; it->next()) ++steps;
  it->seek("m");
  if (it->valid()) (void)it->key();

  LookupState st;
  std::string v;
  (void)t->get("key", &st, &v);
  (void)t->get(std::string(1, '\0'), &st, &v);
  if (!t->index().empty()) (void)t->get(t->largestKey(), &st, &v);
  return 0;
}
