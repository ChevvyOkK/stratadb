# Benchmarks

Reproduce: `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build --target stratadb_bench && ./build/bench/stratadb_bench --runs 5`.
CI runs the same command in the `benchmarks` job and publishes the table in the job summary.

## What is measured

| benchmark | description |
|---|---|
| `fillseq` | 200 000 `put`s of ascending 16-byte keys with 100-byte values, `SyncPolicy::Never` |
| `fillrandom` | the same keys in random order |
| `fillsync` | 1 000 random `put`s with `SyncPolicy::Always` (an fsync per write) |
| `readrandom` | 100 000 `get`s of random existing keys from a database holding 200 000 keys |
| `readmissing` | 100 000 `get`s of keys that are absent but inside the stored key range (only odd numbers are missing, even ones are stored), so a min/max check cannot short-circuit them |

`readrandom` and `readmissing` are run with Bloom filters on (10 bits per key) and off (separate databases, identical data), which isolates what the filters buy.

## Results (CI runner, run 47646083466)

- Hardware: GitHub-hosted `ubuntu-latest` runner, Intel Xeon 6975P-C, 4 logical CPUs, 16 GB RAM (virtualised, shared; the data directory is `/tmp` on the runner's disk)
- Compiler: GCC 15.2.0, CMake build type `Release`
- Runs: 5 per benchmark; median and min..max reported
- All data fits in the OS page cache, so the read numbers measure the engine's CPU cost (block decode, filters, merging), not disk seeks.

| benchmark | ops/run | median ops/s | min..max ops/s | median us/op |
|---|---|---|---|---|
| fillseq | 200000 | 627974 | 586230..634560 | 1.59 |
| fillrandom | 200000 | 533316 | 526915..535404 | 1.88 |
| fillsync (fsync per write) | 1000 | 7878 | 7548..12087 | 126.93 |
| readrandom, Bloom on [2 tables] | 100000 | 83457 | 83045..83780 | 11.98 |
| readrandom, Bloom off [2 tables] | 100000 | 56058 | 55508..56112 | 17.84 |
| readmissing, Bloom on [2 tables] | 100000 | 3033404 | 2954792..3072977 | 0.33 |
| readmissing, Bloom off [2 tables] | 100000 | 42169 | 42083..42185 | 23.71 |

## How to read this

- Bloom filters turn a missing-key lookup from a block read plus decode (~24 us) into a few hash probes (~0.3 us): about 70x here. For existing keys they still help a little (the first table that does not hold the key is skipped).
- `fillsync` shows the price of `SyncPolicy::Always`: roughly 60-70x slower than `Never` on this runner's virtual disk. That gap is exactly the durability trade-off described in `docs/review-M2.md`.
- Existing-key reads are ~12 us because there is no block cache: every `get` reads and decodes a whole 4 KiB block (see Known Limitations).

## Caveats

- Shared CI hardware is noisy; compare the shape (ratios), not absolute numbers. Numbers from a different machine will differ.
- Single-threaded, one key size, one value size, warm page cache, no concurrent readers. Not a substitute for a workload-specific evaluation.
- No comparison with other engines was run, and none is implied.
