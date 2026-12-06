// StrataDB benchmarks: fillseq, fillrandom, fillsync, readrandom, readmissing (Bloom on/off).
// Runs against the real file system. Prints the environment and a Markdown table.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numeric>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "strata/db.hpp"

using namespace strata;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

namespace {

struct Config {
  std::size_t keys = 200000;
  std::size_t reads = 100000;
  std::size_t sync_ops = 1000;
  int runs = 3;
  fs::path dir = fs::temp_directory_path() / "stratadb-bench";
};

std::string keyOf(std::uint64_t i) {
  char b[24];
  std::snprintf(b, sizeof b, "%016llu", static_cast<unsigned long long>(i));
  return b;
}

const std::string& value100() {
  static const std::string v(100, 'v');
  return v;
}

std::unique_ptr<DB> openDb(const fs::path& path, int bloom_bits, SyncPolicy sync) {
  fs::remove_all(path);
  Options o;
  o.sync_policy = sync;
  o.bloom_bits_per_key = bloom_bits;
  std::unique_ptr<DB> db;
  const Status s = DB::open(path.string(), o, &db);
  if (!s.isOk()) {
    std::cerr << "open failed: " << s.toString() << "\n";
    std::exit(1);
  }
  return db;
}

double seconds(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double>(b - a).count(); }

struct Row {
  std::string name;
  std::size_t ops;
  std::vector<double> rates;  // ops/s, one per run
};

double median(std::vector<double> v) {
  std::sort(v.begin(), v.end());
  return v[v.size() / 2];
}

// Even keys 0,2,4,... are stored, odd keys are guaranteed missing but lie inside the key range,
// so lookups of missing keys cannot be rejected by a simple min/max check.
std::vector<std::uint64_t> shuffledStoredKeys(std::size_t n, std::uint64_t seed) {
  std::vector<std::uint64_t> v(n);
  for (std::size_t i = 0; i < n; ++i) v[i] = 2 * i;
  std::mt19937_64 rng(seed);
  std::shuffle(v.begin(), v.end(), rng);
  return v;
}

std::string cpuModel() {
  std::ifstream f("/proc/cpuinfo");
  std::string line;
  while (std::getline(f, line)) {
    if (line.rfind("model name", 0) == 0) return line.substr(line.find(':') + 2);
  }
  return "unknown (no /proc/cpuinfo)";
}

std::string memTotal() {
  std::ifstream f("/proc/meminfo");
  std::string line;
  while (std::getline(f, line)) {
    if (line.rfind("MemTotal", 0) == 0) return line.substr(line.find(':') + 1);
  }
  return "unknown";
}

}  // namespace

int main(int argc, char** argv) {
  Config c;
  for (int i = 1; i + 1 < argc; i += 2) {
    const std::string a = argv[i];
    if (a == "--keys") c.keys = std::stoul(argv[i + 1]);
    else if (a == "--reads") c.reads = std::stoul(argv[i + 1]);
    else if (a == "--runs") c.runs = std::stoi(argv[i + 1]);
    else if (a == "--sync-ops") c.sync_ops = std::stoul(argv[i + 1]);
    else if (a == "--dir") c.dir = argv[i + 1];
  }
  fs::create_directories(c.dir);

  std::cout << "## StrataDB benchmark\n\n";
  std::cout << "- CPU: " << cpuModel() << "\n- Logical CPUs: " << std::thread::hardware_concurrency()
            << "\n- Memory: " << memTotal() << "\n";
#ifdef STRATA_BENCH_COMPILER
  std::cout << "- Compiler: " << STRATA_BENCH_COMPILER << "\n";
#endif
#ifdef STRATA_BENCH_BUILD_TYPE
  std::cout << "- Build type: " << STRATA_BENCH_BUILD_TYPE << "\n";
#endif
  std::cout << "- Data directory: " << c.dir.string() << "\n";
  std::cout << "- Keys: 16 bytes, values: 100 bytes; " << c.keys << " keys stored (even numbers), " << c.reads
            << " reads per read benchmark, " << c.runs << " runs each (median, min..max reported)\n";
  std::cout << "- Fill benchmarks use SyncPolicy::Never; fillsync uses SyncPolicy::Always (" << c.sync_ops
            << " ops). Options otherwise default (4 MiB memtable, 4 KiB blocks, compaction trigger 4).\n\n";

  std::vector<Row> rows;
  const fs::path dbpath = c.dir / "db";

  auto timeFill = [&](const std::string& name, bool random, SyncPolicy sync, std::size_t n) {
    Row row{name, n, {}};
    for (int r = 0; r < c.runs; ++r) {
      auto db = openDb(dbpath, 10, sync);
      std::vector<std::uint64_t> order = shuffledStoredKeys(n, 1 + static_cast<std::uint64_t>(r));
      if (!random) std::sort(order.begin(), order.end());
      const auto t0 = Clock::now();
      for (std::uint64_t k : order) {
        if (!db->put(keyOf(k), value100()).isOk()) std::exit(1);
      }
      row.rates.push_back(static_cast<double>(n) / seconds(t0, Clock::now()));
    }
    rows.push_back(std::move(row));
  };
  timeFill("fillseq", false, SyncPolicy::Never, c.keys);
  timeFill("fillrandom", true, SyncPolicy::Never, c.keys);
  timeFill("fillsync (fsync per write)", true, SyncPolicy::Always, c.sync_ops);

  auto timeReads = [&](const std::string& name, bool missing, int bloom_bits) {
    Row row{name, c.reads, {}};
    auto db = openDb(dbpath, bloom_bits, SyncPolicy::Never);
    for (std::uint64_t k : shuffledStoredKeys(c.keys, 99)) {
      if (!db->put(keyOf(k), value100()).isOk()) std::exit(1);
    }
    if (!db->flush().isOk()) std::exit(1);
    std::string tables;
    (void)db->getProperty("strata.num-tables", &tables);
    for (int r = 0; r < c.runs; ++r) {
      std::mt19937_64 rng(1000 + static_cast<std::uint64_t>(r));
      std::string v;
      std::size_t found = 0;
      const auto t0 = Clock::now();
      for (std::size_t i = 0; i < c.reads; ++i) {
        const std::uint64_t k = 2 * (rng() % c.keys) + (missing ? 1 : 0);
        found += db->get(keyOf(k), &v).isOk() ? 1 : 0;
      }
      row.rates.push_back(static_cast<double>(c.reads) / seconds(t0, Clock::now()));
      if (found != (missing ? 0 : c.reads)) {
        std::cerr << "unexpected hit count in " << name << ": " << found << "\n";
        std::exit(1);
      }
    }
    row.name += " [" + tables + " tables]";
    rows.push_back(std::move(row));
  };
  timeReads("readrandom, Bloom on", false, 10);
  timeReads("readrandom, Bloom off", false, 0);
  timeReads("readmissing, Bloom on", true, 10);
  timeReads("readmissing, Bloom off", true, 0);

  std::cout << "| benchmark | ops/run | median ops/s | min..max ops/s | median us/op |\n|---|---|---|---|---|\n";
  for (auto& r : rows) {
    const double med = median(r.rates);
    const auto mm = std::minmax_element(r.rates.begin(), r.rates.end());
    std::printf("| %s | %zu | %.0f | %.0f..%.0f | %.2f |\n", r.name.c_str(), r.ops, med, *mm.first, *mm.second, 1e6 / med);
  }
  fs::remove_all(c.dir);
  return 0;
}
