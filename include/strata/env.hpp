#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "strata/status.hpp"

namespace strata {

/// Append-only file. Data is durable only after sync() succeeds.
class WritableFile {
 public:
  virtual ~WritableFile() = default;
  virtual Status append(std::string_view data) = 0;
  /// Flushes user-space buffers and asks the OS to persist the file (fsync).
  virtual Status sync() = 0;
  virtual Status close() = 0;
};

/// Read-only file with positional reads; safe to use from several threads.
class RandomAccessFile {
 public:
  virtual ~RandomAccessFile() = default;
  /// Reads up to `n` bytes at `offset`; a short result means end of file.
  virtual Status read(std::uint64_t offset, std::size_t n, std::string* out) const = 0;
  virtual std::uint64_t size() const = 0;
};

/// All file-system access of the engine goes through Env. That is what lets the same
/// engine run on disk (the default Env) and in memory (MemEnv, with crash simulation).
class Env {
 public:
  virtual ~Env() = default;
  virtual Status createDirs(const std::string& path) = 0;
  /// Creates the file (truncating it) or, if `append`, opens it for appending.
  virtual Status newWritableFile(const std::string& path, bool append, std::unique_ptr<WritableFile>* out) = 0;
  virtual Status newRandomAccessFile(const std::string& path, std::unique_ptr<RandomAccessFile>* out) = 0;
  virtual Status readFile(const std::string& path, std::string* out) = 0;
  virtual bool fileExists(const std::string& path) = 0;
  virtual Status removeFile(const std::string& path) = 0;
  /// Atomically renames `from` to `to`, replacing `to` if it exists.
  virtual Status renameFile(const std::string& from, const std::string& to) = 0;
  /// File names (not paths) directly inside `dir`.
  virtual Status listDir(const std::string& dir, std::vector<std::string>* names) = 0;
  /// Persists directory entries (needed after create/rename/remove). No-op where unsupported.
  virtual Status syncDir(const std::string& dir) = 0;

  /// Process-wide Env backed by the real file system.
  static Env* defaultEnv();
};

/// In-memory file system for tests. It also models durability: bytes appended but not yet
/// sync()ed are lost by simulateCrash(). (Directory entries are assumed durable.)
class MemEnv final : public Env {
 public:
  Status createDirs(const std::string& path) override;
  Status newWritableFile(const std::string& path, bool append, std::unique_ptr<WritableFile>* out) override;
  Status newRandomAccessFile(const std::string& path, std::unique_ptr<RandomAccessFile>* out) override;
  Status readFile(const std::string& path, std::string* out) override;
  bool fileExists(const std::string& path) override;
  Status removeFile(const std::string& path) override;
  Status renameFile(const std::string& from, const std::string& to) override;
  Status listDir(const std::string& dir, std::vector<std::string>* names) override;
  Status syncDir(const std::string& dir) override;

  /// Drops every byte that has not been sync()ed, as a power loss would.
  void simulateCrash();
  /// Test helpers: replace or read a file's contents directly (treated as synced).
  void setFileContents(const std::string& path, std::string contents);
  bool fileContents(const std::string& path, std::string* out);

  struct FileState {
    std::mutex mu;
    std::string data;
    std::size_t synced = 0;
  };

 private:
  std::mutex mu_;
  std::map<std::string, std::shared_ptr<FileState>> files_;
};

}  // namespace strata
