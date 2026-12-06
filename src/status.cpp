#include "strata/status.hpp"

namespace strata {

std::string Status::toString() const {
  const char* kind = "OK";
  switch (code_) {
    case Code::Ok: return "OK";
    case Code::NotFound: kind = "NotFound"; break;
    case Code::InvalidArgument: kind = "InvalidArgument"; break;
    case Code::Corruption: kind = "Corruption"; break;
    case Code::IOError: kind = "IOError"; break;
    case Code::NotSupported: kind = "NotSupported"; break;
    case Code::Internal: kind = "Internal"; break;
  }
  return msg_.empty() ? std::string(kind) : std::string(kind) + ": " + msg_;
}

}  // namespace strata
