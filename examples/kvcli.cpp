// kvcli: a tiny command-line front end for StrataDB.
//   kvcli <db-dir> put <key> <value>
//   kvcli <db-dir> get <key>
//   kvcli <db-dir> del <key>
//   kvcli <db-dir> scan [start-key] [limit]
//   kvcli <db-dir> stats
// Exit status: 0 success, 1 key not found or error, 2 usage error.
#include <cstdlib>
#include <iostream>
#include <string>

#include "strata/db.hpp"

namespace {

int usage() {
  std::cerr << "usage: kvcli <db-dir> put <key> <value> | get <key> | del <key> | scan [start-key] [limit] | stats\n";
  return 2;
}

int fail(const strata::Status& s) {
  std::cerr << s.toString() << "\n";
  return 1;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) return usage();
  const std::string dir = argv[1], cmd = argv[2];

  strata::Options options;
  std::unique_ptr<strata::DB> db;
  if (strata::Status s = strata::DB::open(dir, options, &db); !s.isOk()) return fail(s);

  if (cmd == "put" && argc == 5) {
    if (strata::Status s = db->put(argv[3], argv[4]); !s.isOk()) return fail(s);
    return 0;
  }
  if (cmd == "get" && argc == 4) {
    std::string value;
    if (strata::Status s = db->get(argv[3], &value); !s.isOk()) return fail(s);
    std::cout << value << "\n";
    return 0;
  }
  if (cmd == "del" && argc == 4) {
    if (strata::Status s = db->del(argv[3]); !s.isOk()) return fail(s);
    return 0;
  }
  if (cmd == "scan" && argc <= 5) {
    const long limit = argc == 5 ? std::atol(argv[4]) : -1;
    auto it = db->newIterator();
    long n = 0;
    if (argc >= 4) it->seek(argv[3]); else it->seekToFirst();
    for (; it->valid() && (limit < 0 || n < limit); it->next(), ++n) {
      std::cout << it->key() << "\t" << it->value() << "\n";
    }
    return it->status().isOk() ? 0 : fail(it->status());
  }
  if (cmd == "stats" && argc == 3) {
    for (const char* name : {"strata.num-tables", "strata.tiers", "strata.table-entries", "strata.num-flushes",
                             "strata.num-compactions", "strata.memtable-bytes"}) {
      std::string v;
      if (db->getProperty(name, &v)) std::cout << name << " = " << v << "\n";
    }
    return 0;
  }
  return usage();
}
