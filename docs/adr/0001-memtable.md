# ADR 0001: memtable is a `std::map`, not a skip list

Status: accepted (M3)

## Context
The memtable buffers recent writes in sorted order until they are flushed to an SSTable. The usual choice in LSM engines (LevelDB, RocksDB) is a skip list, mainly because it allows lock-free reads concurrent with a single writer and cheap, stable iteration.

## Decision
Use `std::map<std::string, MemEntry, std::less<>>` (a red-black tree) behind the database lock.

## Reasons
- StrataDB's concurrency model (M6) is one writer plus many readers guarded by a `shared_mutex`. Under that model the lock-free property of a skip list buys nothing.
- `std::map` is correct by construction and well tested; a hand-written skip list is a lot of subtle code (random levels, memory ordering) that has to be proven under TSan before it earns its place.
- Transparent comparison (`std::less<>`) lets `get` look up a `string_view` without allocating.
- Iteration and ordered flush are the only other needs, and a tree gives both.

## Consequences
- Per-node allocation overhead is higher than an arena-backed skip list; the memtable byte counter is therefore an estimate (key + value + a constant per node).
- If benchmarks (M7) show the memtable dominating write cost, or if readers must stop taking the shared lock, replace it behind the same small interface (`put/del/get/entries`). That is the point where a skip list becomes justified.
