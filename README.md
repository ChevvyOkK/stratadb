# StrataDB

An embedded key-value storage engine in C++20, built as an LSM-tree in small, reviewed milestones.

> Work in progress. See the Status section at the end.

## Status

- M1 done: public API (`DB::open`, `put`/`get`/`del`), `Status` error model, key/value limits, in-memory backend.
- M2 done: write-ahead log (CRC32C), fsync policies, crash-safe recovery tested by truncating the log at every byte offset.
- M3 done: memtable (ADR 0001), SSTables (data blocks, index, footer with magic + checksum), newest-first reads, atomic flush.
- Next: M4 Bloom filters, tombstone handling, range iteration.
