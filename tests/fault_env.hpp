#pragma once
#include <memory>

#include "strata/env.hpp"

namespace strata {

/// Wraps an Env and "crashes" after `limit` mutating operations: from then on every mutation
/// fails with an IOError. The append that hits the limit is applied only half (a torn write).
/// Combined with MemEnv::simulateCrash() this explores every crash point of a workload.
class FaultEnv final : public Env {
 public:
  FaultEnv(Env* base, long limit) : base_(base), limit_(limit) {}
  long ops() const { return ops_; }
  bool tripped() const { return tripped_; }

  Status createDirs(const std::string& p) override { return base_->createDirs(p); }
  Status newWritableFile(const std::string& p, bool append, std::unique_ptr<WritableFile>* out) override {
    if (!allow()) return crash();
    std::unique_ptr<WritableFile> f;
    if (Status s = base_->newWritableFile(p, append, &f); !s.isOk()) return s;
    out->reset(new File(this, std::move(f)));
    return Status::ok();
  }
  Status newRandomAccessFile(const std::string& p, std::unique_ptr<RandomAccessFile>* out) override {
    return base_->newRandomAccessFile(p, out);
  }
  Status readFile(const std::string& p, std::string* out) override { return base_->readFile(p, out); }
  bool fileExists(const std::string& p) override { return base_->fileExists(p); }
  Status removeFile(const std::string& p) override { return allow() ? base_->removeFile(p) : crash(); }
  Status renameFile(const std::string& a, const std::string& b) override {
    return allow() ? base_->renameFile(a, b) : crash();
  }
  Status listDir(const std::string& d, std::vector<std::string>* n) override { return base_->listDir(d, n); }
  Status syncDir(const std::string& d) override { return allow() ? base_->syncDir(d) : crash(); }

 private:
  class File final : public WritableFile {
   public:
    File(FaultEnv* env, std::unique_ptr<WritableFile> f) : env_(env), f_(std::move(f)) {}
    Status append(std::string_view data) override {
      if (env_->allow()) return f_->append(data);
      (void)f_->append(data.substr(0, data.size() / 2));
      return env_->crash();
    }
    Status sync() override { return env_->allow() ? f_->sync() : env_->crash(); }
    Status close() override { return f_->close(); }

   private:
    FaultEnv* env_;
    std::unique_ptr<WritableFile> f_;
  };

  bool allow() {
    if (limit_ >= 0 && ops_ >= limit_) {
      tripped_ = true;
      return false;
    }
    ++ops_;
    return true;
  }
  static Status crash() { return Status::ioError("injected crash"); }

  Env* base_;
  long limit_;
  long ops_ = 0;
  bool tripped_ = false;
};

}  // namespace strata
