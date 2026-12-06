#pragma once
#include <cstddef>

namespace strata {

class Env;

/// Keys and values are arbitrary byte strings (embedded NULs are fine).
/// Keys are ordered by unsigned lexicographic byte comparison.
constexpr std::size_t kMaxKeySize = 64 * 1024;          // 1 .. 65536 bytes; the empty key is invalid
constexpr std::size_t kMaxValueSize = 16 * 1024 * 1024;  // 0 .. 16 MiB; an empty value is valid

/// When the write-ahead log is fsync()ed. See docs/review-M2.md for the trade-offs.
enum class SyncPolicy {
  /// fsync before every write returns: an acknowledged write survives power loss. Slowest.
  Always,
  /// A background thread fsyncs every `sync_interval_ms`: a crash can lose up to that window.
  Interval,
  /// Never fsync explicitly (only on clean close): data survives a process crash, but a
  /// power loss or OS crash can lose everything the OS had not yet written back.
  Never,
};

struct Options {
  /// Create the database if it does not exist.
  bool create_if_missing = true;
  /// Fail if the database already exists.
  bool error_if_exists = false;
  /// Keep everything in memory (the path is only a label). Used by tests and benchmarks.
  bool in_memory = false;
  SyncPolicy sync_policy = SyncPolicy::Always;
  /// Period of the background fsync for SyncPolicy::Interval.
  unsigned sync_interval_ms = 100;
  /// The memtable is flushed to an SSTable once it holds this many bytes.
  std::size_t memtable_bytes = 4 * 1024 * 1024;
  /// Target size of an SSTable data block (before the block is cut).
  std::size_t block_size = 4096;
  /// Tiered compaction: when this many tables of the same tier sit next to each other they are
  /// merged into one table of the next tier. Values below 2 disable compaction.
  unsigned compaction_trigger = 4;
  /// Bloom filter size per SSTable; 0 disables filters. 10 bits/key gives roughly a 1% false-positive rate.
  int bloom_bits_per_key = 10;
  /// File-system abstraction; nullptr means the real file system (or a private MemEnv
  /// if `in_memory`). Not owned; must outlive the DB.
  Env* env = nullptr;
};

}  // namespace strata
