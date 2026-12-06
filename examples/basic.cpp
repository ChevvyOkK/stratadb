// Minimal tour of the StrataDB API: open, put/get/del, iteration, error handling.
#include <iostream>

#include "strata/db.hpp"

int main() {
  strata::Options options;
  options.in_memory = true;  // nothing touches the disk; drop this line and pass a directory to persist
  std::unique_ptr<strata::DB> db;
  if (strata::Status s = strata::DB::open("example-db", options, &db); !s.isOk()) {
    std::cerr << "open failed: " << s.toString() << "\n";
    return 1;
  }

  // Every call returns a Status; nothing throws across the API.
  if (!db->put("apple", "red").isOk() || !db->put("banana", "yellow").isOk() || !db->put("cherry", "dark red").isOk()) {
    return 1;
  }
  if (!db->del("banana").isOk()) return 1;

  std::string value;
  strata::Status s = db->get("apple", &value);
  std::cout << "apple -> " << (s.isOk() ? value : s.toString()) << "\n";
  s = db->get("banana", &value);
  std::cout << "banana -> " << s.toString() << "\n";  // NotFound: it was deleted
  s = db->put("", "x");
  std::cout << "empty key -> " << s.toString() << "\n";  // InvalidArgument

  // Ordered scan from a starting key. The iterator reads a snapshot.
  auto it = db->newIterator();
  for (it->seek("a"); it->valid(); it->next()) {
    std::cout << "scan: " << it->key() << " = " << it->value() << "\n";
  }
  return it->status().isOk() ? 0 : 1;
}
