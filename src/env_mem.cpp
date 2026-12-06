#include <algorithm>

#include "strata/env.hpp"

namespace strata {
namespace {

class MemWritable final : public WritableFile {
 public:
  explicit MemWritable(std::shared_ptr<MemEnv::FileState> st) : st_(std::move(st)) {}
  Status append(std::string_view data) override {
    std::lock_guard<std::mutex> g(st_->mu);
    st_->data.append(data);
    return Status::ok();
  }
  Status sync() override {
    std::lock_guard<std::mutex> g(st_->mu);
    st_->synced = st_->data.size();
    return Status::ok();
  }
  Status close() override { return Status::ok(); }

 private:
  std::shared_ptr<MemEnv::FileState> st_;
};

class MemRandomAccess final : public RandomAccessFile {
 public:
  explicit MemRandomAccess(std::shared_ptr<MemEnv::FileState> st) : st_(std::move(st)) {}
  Status read(std::uint64_t offset, std::size_t n, std::string* out) const override {
    std::lock_guard<std::mutex> g(st_->mu);
    out->clear();
    if (offset >= st_->data.size()) return Status::ok();
    out->assign(st_->data, static_cast<std::size_t>(offset), n);
    return Status::ok();
  }
  std::uint64_t size() const override {
    std::lock_guard<std::mutex> g(st_->mu);
    return st_->data.size();
  }

 private:
  std::shared_ptr<MemEnv::FileState> st_;
};

}  // namespace

Status MemEnv::createDirs(const std::string&) { return Status::ok(); }

Status MemEnv::newWritableFile(const std::string& path, bool append, std::unique_ptr<WritableFile>* out) {
  std::lock_guard<std::mutex> g(mu_);
  auto it = files_.find(path);
  if (!append || it == files_.end()) {
    it = files_.insert_or_assign(path, std::make_shared<FileState>()).first;
  }
  out->reset(new MemWritable(it->second));
  return Status::ok();
}

Status MemEnv::newRandomAccessFile(const std::string& path, std::unique_ptr<RandomAccessFile>* out) {
  std::lock_guard<std::mutex> g(mu_);
  auto it = files_.find(path);
  if (it == files_.end()) return Status::ioError("no such file: " + path);
  out->reset(new MemRandomAccess(it->second));
  return Status::ok();
}

Status MemEnv::readFile(const std::string& path, std::string* out) {
  std::shared_ptr<FileState> st;
  {
    std::lock_guard<std::mutex> g(mu_);
    auto it = files_.find(path);
    if (it == files_.end()) return Status::ioError("no such file: " + path);
    st = it->second;
  }
  std::lock_guard<std::mutex> g(st->mu);
  *out = st->data;
  return Status::ok();
}

bool MemEnv::fileExists(const std::string& path) {
  std::lock_guard<std::mutex> g(mu_);
  return files_.count(path) != 0;
}

Status MemEnv::removeFile(const std::string& path) {
  std::lock_guard<std::mutex> g(mu_);
  if (files_.erase(path) == 0) return Status::ioError("no such file: " + path);
  return Status::ok();
}

Status MemEnv::renameFile(const std::string& from, const std::string& to) {
  std::lock_guard<std::mutex> g(mu_);
  auto it = files_.find(from);
  if (it == files_.end()) return Status::ioError("no such file: " + from);
  auto st = it->second;
  files_.erase(it);
  files_.insert_or_assign(to, std::move(st));
  return Status::ok();
}

Status MemEnv::listDir(const std::string& dir, std::vector<std::string>* names) {
  std::lock_guard<std::mutex> g(mu_);
  names->clear();
  const std::string prefix = dir + "/";
  for (const auto& [path, st] : files_) {
    (void)st;
    if (path.size() > prefix.size() && path.compare(0, prefix.size(), prefix) == 0 &&
        path.find('/', prefix.size()) == std::string::npos) {
      names->push_back(path.substr(prefix.size()));
    }
  }
  return Status::ok();
}

Status MemEnv::syncDir(const std::string&) { return Status::ok(); }

void MemEnv::simulateCrash() {
  std::lock_guard<std::mutex> g(mu_);
  for (auto& [path, st] : files_) {
    (void)path;
    std::lock_guard<std::mutex> fg(st->mu);
    st->data.resize(st->synced);
  }
}

void MemEnv::setFileContents(const std::string& path, std::string contents) {
  std::lock_guard<std::mutex> g(mu_);
  auto st = std::make_shared<FileState>();
  st->synced = contents.size();
  st->data = std::move(contents);
  files_.insert_or_assign(path, std::move(st));
}

bool MemEnv::fileContents(const std::string& path, std::string* out) { return readFile(path, out).isOk(); }

}  // namespace strata
