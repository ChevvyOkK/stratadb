# StrataDB

An embedded key-value storage engine in C++20, built as an LSM-tree in small, reviewed milestones.

> Work in progress. See the Status section at the end.

## Status

- M1 done: public API (`DB::open`, `put`/`get`/`del`), `Status` error model, key/value limits, in-memory backend.
- M2 done: write-ahead log (CRC32C), fsync policies, crash-safe recovery tested by truncating the log at every byte offset.
- M3 done: memtable (ADR 0001), SSTables (data blocks, index, footer with magic + checksum), newest-first reads, atomic flush.
- M4 done: per-table Bloom filters (measured FPR 0.86% at 10 bits/key), tombstones, merged range iteration over a snapshot.
- M5 done: tiered compaction (ADR 0002), atomic MANIFEST, recovery verified by crashing at every one of 872 file operations of a flush/compaction workload.
- M6 done: one writer + concurrent readers (`write_mu_` + `shared_mutex` + immutable `Version` snapshots), stress tests, TSan job.
- M7 done: libFuzzer targets for decoders, kill -9 crash harness (SIGKILL cycles on a real on-disk DB), benchmarks (see docs/benchmarks.md).
- Next: M8 docs and v0.1.0 release.
