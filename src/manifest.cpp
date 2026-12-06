#include "manifest.hpp"

#include "coding.hpp"
#include "crc32c.hpp"

namespace strata {
namespace {
constexpr std::uint64_t kManifestMagic = 0x464E414D52545354ULL;  // "STSTRMANF"-ish tag, little endian
constexpr std::uint32_t kManifestVersion = 1;
constexpr std::size_t kFixedPart = 8 + 4 + 8 + 8 + 4;
}  // namespace

std::string encodeManifest(const ManifestData& m) {
  std::string out;
  putFixed64(&out, kManifestMagic);
  putFixed32(&out, kManifestVersion);
  putFixed64(&out, m.next_file);
  putFixed64(&out, m.log_number);
  putFixed32(&out, static_cast<std::uint32_t>(m.tables.size()));
  for (const auto& t : m.tables) {
    putFixed64(&out, t.number);
    putFixed32(&out, t.tier);
  }
  putFixed32(&out, crc32c(out.data(), out.size()));
  return out;
}

Status decodeManifest(std::string_view data, ManifestData* m) {
  if (data.size() < kFixedPart + 4) return Status::corruption("MANIFEST too short");
  if (crc32c(data.data(), data.size() - 4) != decodeFixed32(data.data() + data.size() - 4)) {
    return Status::corruption("MANIFEST checksum mismatch");
  }
  const char* p = data.data();
  if (decodeFixed64(p) != kManifestMagic) return Status::corruption("bad MANIFEST magic");
  if (decodeFixed32(p + 8) != kManifestVersion) return Status::notSupported("unknown MANIFEST version");
  ManifestData out;
  out.next_file = decodeFixed64(p + 12);
  out.log_number = decodeFixed64(p + 20);
  const std::uint32_t n = decodeFixed32(p + 28);
  if ((data.size() - kFixedPart - 4) / 12 != n || (data.size() - kFixedPart - 4) % 12 != 0) {
    return Status::corruption("MANIFEST table count does not match its size");
  }
  for (std::uint32_t i = 0; i < n; ++i) {
    const char* q = p + kFixedPart + static_cast<std::size_t>(i) * 12;
    out.tables.push_back({decodeFixed64(q), decodeFixed32(q + 8)});
  }
  *m = std::move(out);
  return Status::ok();
}

Status writeManifest(Env* env, const std::string& dir, const ManifestData& m) {
  const std::string tmp = dir + "/" + kManifestTmpName;
  std::unique_ptr<WritableFile> f;
  if (Status s = env->newWritableFile(tmp, false, &f); !s.isOk()) return s;
  if (Status s = f->append(encodeManifest(m)); !s.isOk()) return s;
  if (Status s = f->sync(); !s.isOk()) return s;
  if (Status s = f->close(); !s.isOk()) return s;
  if (Status s = env->renameFile(tmp, dir + "/" + kManifestName); !s.isOk()) return s;
  return env->syncDir(dir);
}

}  // namespace strata
