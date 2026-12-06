// kill -9 crash-recovery harness (Linux/POSIX).
//
// Repeatedly: fork a child that applies a deterministic operation stream to a real on-disk
// database with SyncPolicy::Always and reports each acknowledged operation over a pipe; kill it
// with SIGKILL at a random moment; reopen the database in the parent and verify that
//   * every operation the child reported as acknowledged is present, and
//   * at most one further (in-flight or unreported) operation is present, and
//   * the result is exactly the state of a prefix of the operation stream.
// The same directory is reused across iterations, so recovery of a recovered database is tested too.
//
// Scope: this models a *process* crash (the OS keeps its page cache). Power loss is modelled by
// the MemEnv/FaultEnv tests, not here.
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <vector>

#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

#include "strata/db.hpp"

using namespace strata;
namespace fs = std::filesystem;

namespace {

struct Op {
  bool del;
  std::string key, value;
};

// Operation i is a pure function of (seed, i), so parent and child agree without communication.
Op opAt(std::uint64_t seed, std::uint64_t i) {
  std::mt19937_64 rng(seed * 0x9E3779B97F4A7C15ULL + i);
  Op op;
  op.key = "key" + std::to_string(rng() % 200);
  op.del = rng() % 5 == 0;
  if (!op.del) op.value = std::string(10 + rng() % 90, static_cast<char>('a' + rng() % 26)) + std::to_string(i);
  return op;
}

Options dbOptions() {
  Options o;
  o.sync_policy = SyncPolicy::Always;
  o.memtable_bytes = 3 * 1024;  // flush every few dozen operations
  o.block_size = 256;
  o.compaction_trigger = 3;
  return o;
}

using Model = std::map<std::string, std::string>;

Model modelAfter(std::uint64_t seed, std::uint64_t n) {
  Model m;
  for (std::uint64_t i = 0; i < n; ++i) {
    Op op = opAt(seed, i);
    if (op.del) m.erase(op.key); else m[op.key] = op.value;
  }
  return m;
}

[[noreturn]] void childMain(const std::string& dir, std::uint64_t seed, std::uint64_t start, int fd) {
  std::unique_ptr<DB> db;
  if (!DB::open(dir, dbOptions(), &db).isOk()) _exit(3);
  for (std::uint64_t i = start;; ++i) {
    const Op op = opAt(seed, i);
    const Status s = op.del ? db->del(op.key) : db->put(op.key, op.value);
    if (!s.isOk()) _exit(4);
    const std::uint64_t acked = i + 1;
    if (write(fd, &acked, sizeof acked) != static_cast<ssize_t>(sizeof acked)) _exit(5);
  }
}

}  // namespace

int main(int argc, char** argv) {
  const int iterations = argc > 1 ? std::atoi(argv[1]) : 25;
  const std::uint64_t seed = argc > 2 ? std::strtoull(argv[2], nullptr, 10) : 12345;
  const fs::path dir = fs::temp_directory_path() / ("stratadb-crash-" + std::to_string(getpid()));
  fs::remove_all(dir);
  std::mt19937_64 rng(seed);

  std::uint64_t durable = 0;  // length of the operation prefix known to be in the database
  std::uint64_t total_acked = 0, kills = 0;
  for (int iter = 0; iter < iterations; ++iter) {
    int fds[2];
    if (pipe(fds) != 0) return 2;
    const pid_t pid = fork();
    if (pid < 0) return 2;
    if (pid == 0) {
      close(fds[0]);
      childMain(dir.string(), seed, durable, fds[1]);
    }
    close(fds[1]);
    usleep(static_cast<useconds_t>(3000 + rng() % 60000));  // let it open, run, flush, compact...
    kill(pid, SIGKILL);
    int status = 0;
    waitpid(pid, &status, 0);
    if (!WIFSIGNALED(status) || WTERMSIG(status) != SIGKILL) {
      std::cerr << "iteration " << iter << ": child exited by itself (status " << status << ")\n";
      return 1;
    }
    ++kills;

    std::uint64_t acked = durable;  // highest acknowledgement the child managed to report
    std::uint64_t v = 0;
    while (read(fds[0], &v, sizeof v) == static_cast<ssize_t>(sizeof v)) acked = v;
    close(fds[0]);
    total_acked += acked - durable;

    std::unique_ptr<DB> db;
    Status s = DB::open(dir.string(), dbOptions(), &db);
    if (!s.isOk()) {
      std::cerr << "iteration " << iter << ": recovery failed: " << s.toString() << "\n";
      return 1;
    }
    Model got;
    auto it = db->newIterator();
    for (it->seekToFirst(); it->valid(); it->next()) got[std::string(it->key())] = std::string(it->value());
    if (!it->status().isOk()) {
      std::cerr << "iteration " << iter << ": iterator error: " << it->status().toString() << "\n";
      return 1;
    }
    // Acknowledged operations must all be there; one more (in flight at the kill) may be.
    if (got == modelAfter(seed, acked)) {
      durable = acked;
    } else if (got == modelAfter(seed, acked + 1)) {
      durable = acked + 1;
    } else {
      std::cerr << "iteration " << iter << ": state matches neither " << acked << " nor " << acked + 1
                << " operations: an acknowledged write was lost or the state is inconsistent\n";
      return 1;
    }
    it.reset();
    db.reset();
  }
  std::cout << "kill -9 harness: " << kills << " kills, " << total_acked
            << " acknowledged operations verified, final prefix length " << durable << ", no loss\n";
  fs::remove_all(dir);
  return 0;
}
