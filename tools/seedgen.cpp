// Writes valid WAL / MANIFEST / SSTable files as the starting corpus for the fuzzers.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>

#include "entry.hpp"
#include "manifest.hpp"
#include "strata/env.hpp"
#include "table.hpp"
#include "wal.hpp"

using namespace strata;
namespace fs = std::filesystem;

static void dump(const fs::path& p, const std::string& data) {
  std::ofstream(p, std::ios::binary).write(data.data(), static_cast<std::streamsize>(data.size()));
}

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "usage: seedgen <out-dir>\n";
    return 2;
  }
  const fs::path out = argv[1];
  fs::create_directories(out / "wal");
  fs::create_directories(out / "sstable");

  MemEnv env;
  {
    std::unique_ptr<WritableFile> f;
    (void)env.newWritableFile("wal", false, &f);
    WalWriter w(std::move(f));
    for (int i = 0; i < 6; ++i) {
      std::string payload;
      encodeEntry(&payload, i % 3 == 2 ? ValueType::Deletion : ValueType::Value, "key" + std::to_string(i),
                  i % 3 == 2 ? "" : "value" + std::to_string(i));
      (void)w.addRecord(payload);
    }
    std::string data;
    (void)env.readFile("wal", &data);
    dump(out / "wal" / "log.bin", data);
  }
  {
    ManifestData m;
    m.next_file = 12;
    m.log_number = 9;
    m.tables = {{11, 0}, {7, 1}};
    dump(out / "wal" / "manifest.bin", encodeManifest(m));
  }
  for (int bloom : {0, 10}) {
    std::unique_ptr<WritableFile> f;
    (void)env.newWritableFile("t", false, &f);
    TableBuilder b(std::move(f), 64, bloom);
    for (int i = 0; i < 40; ++i) {
      char k[16];
      std::snprintf(k, sizeof k, "key%03d", i);
      (void)b.add(i % 9 == 4 ? ValueType::Deletion : ValueType::Value, k, i % 9 == 4 ? "" : "value");
    }
    (void)b.finish();
    std::string data;
    (void)env.readFile("t", &data);
    dump(out / "sstable" / (bloom ? "table-bloom.bin" : "table-plain.bin"), data);
  }
  std::cout << "seeds written to " << out << "\n";
  return 0;
}
