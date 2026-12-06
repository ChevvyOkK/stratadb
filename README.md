# StrataDB

An embedded, persistent key-value storage engine in C++20, built as an LSM-tree: a write-ahead log, a sorted in-memory memtable, immutable SSTables with Bloom filters, and tiered compaction. It is a learning-grade engine written to be **small enough to read in an evening and tested hard enough to trust its crash-recovery claims**. It is not a RocksDB replacement and makes no performance-parity claim.

```cpp
#include "strata/db.hpp"

strata::Options options;                 // sync_policy defaults to Always (durable)
std::unique_ptr<strata::DB> db;
strata::Status s = strata::DB::open("/var/lib/mydb", options, &db);   // no exceptions cross the API
db->put("user:1", "alice");
std::string v;
if (db->get("user:1", &v).isOk()) { /* ... */ }
auto it = db->newIterator();             // snapshot, ascending order
for (it->seek("user:"); it->valid(); it->next()) { /* it->key(), it->value() */ }
```

More in [`examples/`](examples/): `basic.cpp` (API tour) and `kvcli.cpp` (a command-line tool: `kvcli <dir> put|get|del|scan|stats`).

## Architecture

```mermaid
flowchart LR
  C[put / del] --> W[WAL<br/>crc32c records]
  W --> M[memtable<br/>std::map + tombstones]
  M -- "flush: tmp, fsync, rename" --> T0[SSTable tier 0]
  T0 -- "N adjacent same-tier tables" --> T1[SSTable tier 1] --> T2[tier 2 ...]
  MF[(MANIFEST<br/>atomic rename)] -. lists live tables, log_number .-> T0
  G[get] --> M
  G --> B{Bloom filter} --> T0
  B --> T1
  I[iterator] --> MI[merging iterator<br/>newest wins, tombstones hidden]
  MI --> M
  MI --> T0
  MI --> T1
```

| Area | What it does |
|---|---|
| API | `DB::open/put/get/del/flush/newIterator/getProperty`; every call returns a `Status`; keys 1..64 KiB, values 0..16 MiB, arbitrary bytes |
| Durability | WAL with length + CRC-32C per record; `SyncPolicy` `Always` / `Interval` (N ms) / `Never`; recovery replays the valid prefix and stops cleanly at a torn or corrupt tail |
| Storage | memtable ([ADR 0001](docs/adr/0001-memtable.md)) flushed to immutable SSTables: data blocks, index block, Bloom filter block, footer with magic + checksum ([format](docs/format.md)) |
| Compaction | tiered, adjacent same-tier tables merge into the next tier; tombstones dropped only at the bottom ([ADR 0002](docs/adr/0002-compaction.md)) |
| Metadata | `MANIFEST` snapshot replaced atomically; orphan files from crashed flushes/compactions are deleted at open |
| Concurrency | one writer at a time, many concurrent readers that never wait for disk I/O; readers and iterators use immutable `Version` snapshots |

## How it is tested

Everything below runs in CI on Linux (GCC, Clang), Windows (MSVC), plus separate ASan+UBSan, TSan, fuzzing, crash-harness and benchmark jobs.

- **Unit and model tests:** 45 doctest cases, ~180 000 assertions (CRC vectors, WAL, SSTable, Bloom, iterators, compaction, manifest, API limits). Randomised operations are checked against `std::map`.
- **WAL truncated at every byte offset** and **every single-byte flip** of a log, a table, and a manifest: recovery returns a consistent prefix or reports corruption, never a wrong value.
- **Crash at every file operation:** a fault-injecting `Env` "crashes" a flush/compaction workload after each of its 872 mutating file operations (the in-flight append is torn in half), drops unsynced bytes, reopens, and checks that every acknowledged write survived and the state is a valid prefix.
- **kill -9 harness (Linux):** a child process writes to a real on-disk database and is `SIGKILL`ed at random moments, 300 times per CI run across three seeds, reusing one directory; no acknowledged write was lost. (This covers process crashes; power loss is covered by the fault-injection tests above.)
- **Concurrency stress + TSan:** 4 readers and iterators against a writer that constantly flushes and compacts, checking monotonic reads and snapshot invariants; also multi-writer and background-fsync tests.
- **Fuzzing:** libFuzzer + ASan/UBSan on the WAL/entry/MANIFEST/Bloom decoders and on SSTable reading, seeded with valid files.

## Benchmarks

Measured in CI on a shared 4-vCPU GitHub runner (Xeon 6975P-C, GCC 15.2 Release, data in page cache; 5 runs, median). Full method, caveats and the raw table: [`docs/benchmarks.md`](docs/benchmarks.md).

| benchmark | median ops/s |
|---|---|
| fillseq / fillrandom (no fsync) | 628 k / 533 k |
| fillsync (fsync per write) | 7.9 k |
| readrandom, Bloom on / off | 83 k / 56 k |
| readmissing, Bloom on / off | 3.0 M / 42 k |

No comparison with other engines was performed.

## Build

```
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```
Requires CMake 3.20+ and a C++20 compiler (GCC, Clang, MSVC). Tests download doctest. Options: `STRATA_SANITIZE`, `STRATA_TSAN`, `STRATA_FUZZ` (Clang), `STRATA_WERROR`.

## Known limitations

- **No block cache:** every `get` reads and decodes a whole 4 KiB block (existing-key reads cost ~12 us on the benchmark machine even with a warm OS cache).
- **Flush and compaction run synchronously in the writing thread**, so an individual `put` can see a long latency tail. Writers are serialized; there is no batch/atomic multi-key write and no transactions.
- **Iterators copy the memtable** on creation; forward iteration only (no reverse, no upper bound, no range delete).
- **No lock file:** opening the same directory from two processes is not prevented and will corrupt it.
- **Prefix recovery:** damage in the middle of a log discards the later records of that log (and `Interval`/`Never` policies can lose recent writes on power loss, by design).
- **Directory fsync is a no-op on Windows**; there rename durability relies on the file system. The crash models treat file-name operations as immediately durable and do not model write reordering across files.
- Table indexes are held fully in memory; all tables are scanned by iterators (no key-range pruning); no compression.
- On-disk format version 1 is not stable; no upgrade path is promised. CI covers Linux and Windows only.

## Documentation

- [`docs/format.md`](docs/format.md): on-disk format and recovery rules
- [`docs/adr/`](docs/adr/): architecture decision records
- `docs/review-M1.md` ... `docs/review-M8.md`: per-milestone reviews in Russian (reading order, decisions, interview questions, a self-task)
- [`docs/interview-notes.md`](docs/interview-notes.md): interview preparation notes (Russian)

## Кратко по-русски

StrataDB: встраиваемое хранилище ключ-значение на C++20 (LSM-дерево: WAL, memtable, SSTable с Bloom-фильтрами, tiered-компактация, MANIFEST). Главный акцент: проверяемая устойчивость к сбоям (обрезка лога по каждому байту, падение на каждой файловой операции, kill -9) и честные ограничения. Разбор решений и вопросы для собеседования: `docs/review-M*.md`, `docs/interview-notes.md`.

## Status

All milestones M1-M8 are complete; current release: v0.1.0. License: MIT.
