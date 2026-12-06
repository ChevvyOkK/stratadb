#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <system_error>

#include "strata/env.hpp"

#ifdef _WIN32
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace strata {
namespace {

namespace fs = std::filesystem;

Status errnoStatus(const std::string& what, const std::string& path) {
  return Status::ioError(what + " " + path + ": " + std::strerror(errno));
}

int seek64(std::FILE* f, std::uint64_t off) {
#ifdef _WIN32
  return _fseeki64(f, static_cast<long long>(off), SEEK_SET);
#else
  return fseeko(f, static_cast<off_t>(off), SEEK_SET);
#endif
}

class PosixWritable final : public WritableFile {
 public:
  PosixWritable(std::FILE* f, std::string path) : f_(f), path_(std::move(path)) {}
  ~PosixWritable() override {
    if (f_ != nullptr) std::fclose(f_);
  }
  Status append(std::string_view data) override {
    if (!data.empty() && std::fwrite(data.data(), 1, data.size(), f_) != data.size()) return errnoStatus("write", path_);
    return Status::ok();
  }
  Status sync() override {
    if (std::fflush(f_) != 0) return errnoStatus("flush", path_);
#ifdef _WIN32
    if (_commit(_fileno(f_)) != 0) return errnoStatus("fsync", path_);
#else
    if (::fsync(::fileno(f_)) != 0) return errnoStatus("fsync", path_);
#endif
    return Status::ok();
  }
  Status close() override {
    if (f_ == nullptr) return Status::ok();
    std::FILE* f = f_;
    f_ = nullptr;
    if (std::fclose(f) != 0) return errnoStatus("close", path_);
    return Status::ok();
  }

 private:
  std::FILE* f_;
  std::string path_;
};

class PosixRandomAccess final : public RandomAccessFile {
 public:
  PosixRandomAccess(std::FILE* f, std::string path, std::uint64_t size) : f_(f), path_(std::move(path)), size_(size) {}
  ~PosixRandomAccess() override { std::fclose(f_); }
  Status read(std::uint64_t offset, std::size_t n, std::string* out) const override {
    std::lock_guard<std::mutex> g(mu_);
    out->clear();
    if (offset >= size_) return Status::ok();
    const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(n, size_ - offset));
    out->resize(want);
    if (seek64(f_, offset) != 0) return errnoStatus("seek", path_);
    const std::size_t got = std::fread(out->data(), 1, want, f_);
    out->resize(got);
    if (got != want && std::ferror(f_)) return errnoStatus("read", path_);
    return Status::ok();
  }
  std::uint64_t size() const override { return size_; }

 private:
  mutable std::mutex mu_;
  std::FILE* f_;
  std::string path_;
  std::uint64_t size_;
};

class PosixEnv final : public Env {
 public:
  Status createDirs(const std::string& path) override {
    std::error_code ec;
    fs::create_directories(path, ec);
    if (ec) return Status::ioError("mkdir " + path + ": " + ec.message());
    return Status::ok();
  }
  Status newWritableFile(const std::string& path, bool append, std::unique_ptr<WritableFile>* out) override {
    std::FILE* f = std::fopen(path.c_str(), append ? "ab" : "wb");
    if (f == nullptr) return errnoStatus("open", path);
    out->reset(new PosixWritable(f, path));
    return Status::ok();
  }
  Status newRandomAccessFile(const std::string& path, std::unique_ptr<RandomAccessFile>* out) override {
    std::error_code ec;
    const auto sz = fs::file_size(path, ec);
    if (ec) return Status::ioError("stat " + path + ": " + ec.message());
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (f == nullptr) return errnoStatus("open", path);
    out->reset(new PosixRandomAccess(f, path, sz));
    return Status::ok();
  }
  Status readFile(const std::string& path, std::string* out) override {
    std::ifstream in(path, std::ios::binary);
    if (!in) return Status::ioError("cannot open " + path);
    out->assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    if (in.bad()) return Status::ioError("read error on " + path);
    return Status::ok();
  }
  bool fileExists(const std::string& path) override {
    std::error_code ec;
    return fs::exists(path, ec);
  }
  Status removeFile(const std::string& path) override {
    std::error_code ec;
    if (!fs::remove(path, ec) || ec) return Status::ioError("remove " + path + ": " + ec.message());
    return Status::ok();
  }
  Status renameFile(const std::string& from, const std::string& to) override {
    std::error_code ec;
    fs::rename(from, to, ec);
    if (ec) return Status::ioError("rename " + from + ": " + ec.message());
    return Status::ok();
  }
  Status listDir(const std::string& dir, std::vector<std::string>* names) override {
    std::error_code ec;
    names->clear();
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
      names->push_back(it->path().filename().string());
    }
    if (ec) return Status::ioError("list " + dir + ": " + ec.message());
    return Status::ok();
  }
  Status syncDir(const std::string& dir) override {
#ifdef _WIN32
    (void)dir;
#else
    int fd = ::open(dir.c_str(), O_RDONLY);
    if (fd < 0) return errnoStatus("open dir", dir);
    const int rc = ::fsync(fd);
    ::close(fd);
    if (rc != 0) return errnoStatus("fsync dir", dir);
#endif
    return Status::ok();
  }
};

}  // namespace

Env* Env::defaultEnv() {
  static PosixEnv env;
  return &env;
}

}  // namespace strata
