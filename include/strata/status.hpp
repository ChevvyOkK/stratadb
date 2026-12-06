#pragma once
#include <string>
#include <string_view>
#include <utility>

namespace strata {

/// Result of every fallible operation. StrataDB never throws across its public API:
/// anything that can go wrong (bad input, I/O failure, corrupt data, even an allocation
/// failure) is reported through a Status.
class [[nodiscard]] Status {
 public:
  enum class Code { Ok, NotFound, InvalidArgument, Corruption, IOError, NotSupported, Internal };

  Status() = default;

  static Status ok() { return Status(); }
  static Status notFound(std::string msg = {}) { return {Code::NotFound, std::move(msg)}; }
  static Status invalidArgument(std::string msg) { return {Code::InvalidArgument, std::move(msg)}; }
  static Status corruption(std::string msg) { return {Code::Corruption, std::move(msg)}; }
  static Status ioError(std::string msg) { return {Code::IOError, std::move(msg)}; }
  static Status notSupported(std::string msg) { return {Code::NotSupported, std::move(msg)}; }
  static Status internal(std::string msg) { return {Code::Internal, std::move(msg)}; }

  bool isOk() const { return code_ == Code::Ok; }
  bool isNotFound() const { return code_ == Code::NotFound; }
  bool isInvalidArgument() const { return code_ == Code::InvalidArgument; }
  bool isCorruption() const { return code_ == Code::Corruption; }
  bool isIOError() const { return code_ == Code::IOError; }
  bool isNotSupported() const { return code_ == Code::NotSupported; }
  Code code() const { return code_; }
  const std::string& message() const { return msg_; }

  /// "OK", or "<Kind>: <message>".
  std::string toString() const;

 private:
  Status(Code c, std::string m) : code_(c), msg_(std::move(m)) {}
  Code code_ = Code::Ok;
  std::string msg_;
};

}  // namespace strata
