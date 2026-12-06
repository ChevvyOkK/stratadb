# ADR 0002: tiered compaction (size-tiered family) and a snapshot MANIFEST

Status: accepted (M5)

## Context
Every flush adds a table, so reads and Bloom-filter checks grow with the number of tables. Compaction merges tables to bound that. The two classic strategies are leveled (LevelDB-style: sorted, non-overlapping runs per level, low read and space amplification, high write amplification) and size-tiered (merge similar tables, low write amplification, higher read/space amplification).

## Decision
Tiered compaction. Each table carries a *tier* (0 = fresh from a flush). When `compaction_trigger` (default 4) **adjacent** tables share a tier they are merged into one table of the next tier. A MANIFEST holds the full list of live tables (in recency order, with tiers) and is replaced atomically.

## Reasons
- Much simpler to get right than leveled: no key-range partitioning, no overlap bookkeeping, no picking by key range. The only invariant is "the table list is ordered newest first", and merging an *adjacent* run in place preserves it.
- The tier is a stored label, not derived from file size, so behaviour is deterministic and testable.
- Tombstones can be dropped exactly when the merged run includes the oldest table (nothing older to resurrect).
- The MANIFEST is a **snapshot**, not an append-only edit log: tiny (12 bytes per table), written with tmp + fsync + rename + dir fsync, so recovery is "read one file". An edit log would scale better with thousands of tables, which is out of scope.
- Because the MANIFEST also stores `log_number`, WAL files covered by tables are ignored on recovery, which removes the stale-log hazard of M3.

## Consequences
- Read amplification is bounded by about `trigger - 1` tables per tier times the number of tiers (logarithmic in data size), not by 1 per level. Bloom filters (M4) are what keeps this affordable for point reads.
- Space amplification can reach roughly the trigger factor during a merge (inputs and output coexist).
- Compaction runs synchronously in the writer's thread (M6 keeps it off the readers' path but does not make it background); a flush can therefore have a long tail latency. Listed in Known Limitations.
- Range scans merge all tables; there is no key-range pruning.
