# StrataDB

An embedded key-value storage engine in C++20, built as an LSM-tree in small, reviewed milestones.

> Work in progress. See the Status section at the end.

## Status

- M1 done: public API (`DB::open`, `put`/`get`/`del`), `Status` error model, key/value limits, in-memory backend.
- Next: M2 write-ahead log with CRC32C and crash-recovery tests.
