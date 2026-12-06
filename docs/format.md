# On-disk format (format version 1)

All integers are little endian. Checksums are CRC-32C (Castagnoli). The format is versioned but **not yet stable**: version 1 may change before a 1.0 release.

## Directory layout

```
<db>/STRATADB        marker file; its presence means "a database lives here"
<db>/MANIFEST        current metadata snapshot (replaced atomically)
<db>/NNNNNN.log     write-ahead log(s); NNNNNN is a global file number
<db>/NNNNNN.sst     immutable sorted tables
<db>/NNNNNN.tmp     table under construction (deleted at open)
<db>/MANIFEST.tmp   MANIFEST under construction (deleted at open)
```
File numbers come from one counter shared by logs, tables and temp files.

## Entry (WAL payload and table block record)

```
type u8 (0 = delete/tombstone, 1 = put) | key_len u32 | key | value_len u32 | value
```
Keys are 1..65536 bytes; values 0..16 MiB (tombstones carry an empty value). Order is unsigned bytewise lexicographic.

## Write-ahead log

A log is a sequence of records:

```
crc32c u32 | length u32 | payload (one entry)
```
The CRC covers the 4 `length` bytes and the payload. Replay accepts the longest prefix of valid records; a truncated header/payload, a length above the maximum (key + value + framing), or a CRC mismatch ends replay, and the remaining bytes are reported as discarded.

## SSTable

```
[data block][crc u32] ... [data block][crc u32]
[filter block][crc u32]          (absent if Bloom filters are off)
[index block][crc u32]
[footer: 48 bytes]
```
- **Data block:** consecutive entries, cut when the block reaches `block_size` bytes. Keys strictly increase across the whole table. The CRC covers the block contents.
- **Index block:** one entry per data block: key = last key of the block, value = 12-byte handle (`offset u64 | size u32`, `size` excluding the CRC).
- **Filter block:** Bloom filter: bit array followed by one byte holding the number of probes `k` (1..30). Bit positions are `(h1 + i*h2) mod nbits` with `h1`/`h2` taken from a 64-bit FNV-1a-based key hash.
- **Footer:**

| bytes | field |
|---|---|
| 0..8 | filter block offset (`0` if absent) |
| 8..12 | filter block size (`0` if absent) |
| 12..20 | index block offset |
| 20..24 | index block size |
| 24..32 | number of entries (tombstones included) |
| 32..36 | format version (`1`) |
| 36..40 | CRC-32C of bytes 0..36 |
| 40..48 | magic `0x5354524154414442` (the ASCII bytes "STRATADB" read most-significant byte first; stored little endian like every integer) |

The reader validates magic, footer CRC, version, that every handle lies inside the file, that index keys are sorted, and every block's CRC before use.

## MANIFEST

```
magic u64 | format_version u32 | next_file u64 | log_number u64 | table_count u32 |
table_count x { file_number u64 | tier u32 }   (newest table first) | crc32c u32 (all preceding bytes)
```
`log_number`: logs numbered below it are fully contained in tables and ignored. The file is replaced by writing `MANIFEST.tmp`, fsync, `rename`, fsync of the directory.

## Recovery rules (open)

1. Read MANIFEST (absent = empty database). A damaged MANIFEST or a listed-but-unreadable table is `Corruption`, never silently skipped.
2. Delete `*.tmp`, tables not in the MANIFEST, and logs below `log_number`.
3. Open listed tables; replay remaining logs in number order into the memtable (valid prefix of each).
4. Write the recovered memtable into a fresh log, point the MANIFEST at it, delete the replayed logs.
