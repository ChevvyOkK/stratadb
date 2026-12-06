#include "table.hpp"

#include <algorithm>
#include <atomic>

#include "coding.hpp"
#include "crc32c.hpp"

namespace strata {
namespace {

void encodeHandle(std::string* dst, const BlockHandle& h) {
  putFixed64(dst, h.offset);
  putFixed32(dst, h.size);
}

BlockHandle decodeHandle(const char* p) { return {decodeFixed64(p), decodeFixed32(p + 8)}; }

}  // namespace

TableBuilder::TableBuilder(std::unique_ptr<WritableFile> file, std::size_t block_size, int bloom_bits_per_key)
    : file_(std::move(file)), block_size_(block_size), bloom_bits_(bloom_bits_per_key) {}

TableBuilder::~TableBuilder() = default;

Status TableBuilder::writeBlock(const std::string& contents, BlockHandle* handle) {
  handle->offset = offset_;
  handle->size = static_cast<std::uint32_t>(contents.size());
  std::string out = contents;
  putFixed32(&out, crc32c(contents.data(), contents.size()));
  offset_ += out.size();
  return file_->append(out);
}

Status TableBuilder::flushBlock() {
  if (block_.empty()) return Status::ok();
  BlockHandle h;
  if (Status s = writeBlock(block_, &h); !s.isOk()) return s;
  std::string hv;
  encodeHandle(&hv, h);
  encodeEntry(&index_, ValueType::Value, last_key_, hv);
  block_.clear();
  return Status::ok();
}

Status TableBuilder::add(ValueType type, std::string_view key, std::string_view value) {
  if (finished_) return Status::internal("TableBuilder already finished");
  if (num_entries_ > 0 && !(last_key_ < key)) return Status::internal("keys must be added in increasing order");
  encodeEntry(&block_, type, key, value);
  last_key_.assign(key);
  ++num_entries_;
  if (bloom_bits_ > 0) key_hashes_.push_back(BloomFilter::hashKey(key));
  if (block_.size() >= block_size_) return flushBlock();
  return Status::ok();
}

Status TableBuilder::finish() {
  if (finished_) return Status::internal("TableBuilder already finished");
  finished_ = true;
  if (Status s = flushBlock(); !s.isOk()) return s;
  BlockHandle filter_h, index_h;
  if (bloom_bits_ > 0 && !key_hashes_.empty()) {
    if (Status s = writeBlock(BloomFilter::build(key_hashes_, bloom_bits_), &filter_h); !s.isOk()) return s;
  }
  if (Status s = writeBlock(index_, &index_h); !s.isOk()) return s;
  std::string footer;
  putFixed64(&footer, filter_h.offset);
  putFixed32(&footer, filter_h.size);
  putFixed64(&footer, index_h.offset);
  putFixed32(&footer, index_h.size);
  putFixed64(&footer, num_entries_);
  putFixed32(&footer, kTableFormatVersion);
  putFixed32(&footer, crc32c(footer.data(), footer.size()));
  putFixed64(&footer, kTableMagic);
  offset_ += footer.size();
  if (Status s = file_->append(footer); !s.isOk()) return s;
  if (Status s = file_->sync(); !s.isOk()) return s;
  return file_->close();
}

Status Table::open(Env* env, const std::string& path, std::uint64_t number, std::shared_ptr<Table>* out) {
  std::shared_ptr<Table> t(new Table());
  t->env_ = env;
  t->path_ = path;
  t->number_ = number;
  if (Status s = env->newRandomAccessFile(path, &t->file_); !s.isOk()) return s;
  if (Status s = t->init(); !s.isOk()) return s;
  *out = std::move(t);
  return Status::ok();
}

Table::~Table() {
  file_.reset();  // close the handle first: some platforms cannot delete open files
  if (obsolete_.load()) (void)env_->removeFile(path_);
}

Status Table::init() {
  const std::uint64_t size = file_->size();
  if (size < kFooterSize) return Status::corruption("table too small: " + path_);
  std::string footer;
  if (Status s = file_->read(size - kFooterSize, kFooterSize, &footer); !s.isOk()) return s;
  if (footer.size() != kFooterSize) return Status::corruption("short footer read: " + path_);
  const char* f = footer.data();
  if (decodeFixed64(f + 40) != kTableMagic) return Status::corruption("bad table magic: " + path_);
  if (crc32c(f, 36) != decodeFixed32(f + 36)) return Status::corruption("bad footer checksum: " + path_);
  if (decodeFixed32(f + 32) != kTableFormatVersion) return Status::notSupported("unknown table format version");
  const BlockHandle filter_h{decodeFixed64(f), decodeFixed32(f + 8)};
  const BlockHandle index_h{decodeFixed64(f + 12), decodeFixed32(f + 20)};
  num_entries_ = decodeFixed64(f + 24);
  const std::uint64_t body = size - kFooterSize;
  auto inBounds = [&](const BlockHandle& h) { return h.offset <= body && h.size + kBlockCrcSize <= body - h.offset; };
  if (!inBounds(index_h) || (filter_h.size != 0 && !inBounds(filter_h))) {
    return Status::corruption("block handle out of range: " + path_);
  }

  auto readRaw = [&](const BlockHandle& h, std::string* contents) -> Status {
    std::string buf;
    if (Status s = file_->read(h.offset, h.size + kBlockCrcSize, &buf); !s.isOk()) return s;
    if (buf.size() != h.size + kBlockCrcSize) return Status::corruption("short block read: " + path_);
    if (crc32c(buf.data(), h.size) != decodeFixed32(buf.data() + h.size)) {
      return Status::corruption("block checksum mismatch: " + path_);
    }
    buf.resize(h.size);
    *contents = std::move(buf);
    return Status::ok();
  };

  std::string index_contents;
  if (Status s = readRaw(index_h, &index_contents); !s.isOk()) return s;
  std::string_view in = index_contents;
  while (!in.empty()) {
    ValueType type;
    std::string_view k, v;
    if (!readEntry(&in, &type, &k, &v) || v.size() != kBlockHandleSize) return Status::corruption("bad index block: " + path_);
    IndexEntry e{std::string(k), decodeHandle(v.data())};
    if (!index_.empty() && !(index_.back().last_key < e.last_key)) return Status::corruption("index not sorted: " + path_);
    if (!inBounds(e.handle)) return Status::corruption("data handle out of range: " + path_);
    index_.push_back(std::move(e));
  }
  if (filter_h.size != 0) {
    std::string filter_contents;
    if (Status s = readRaw(filter_h, &filter_contents); !s.isOk()) return s;
    filter_ = BloomFilter::parse(std::move(filter_contents));
    if (!filter_) return Status::corruption("bad filter block: " + path_);
  }
  return Status::ok();
}

Status Table::readBlock(const BlockHandle& h, std::vector<BlockEntry>* out) const {
  std::string buf;
  if (Status s = file_->read(h.offset, h.size + kBlockCrcSize, &buf); !s.isOk()) return s;
  if (buf.size() != h.size + kBlockCrcSize) return Status::corruption("short block read: " + path_);
  if (crc32c(buf.data(), h.size) != decodeFixed32(buf.data() + h.size)) {
    return Status::corruption("block checksum mismatch: " + path_);
  }
  out->clear();
  std::string_view in(buf.data(), h.size);
  while (!in.empty()) {
    ValueType type;
    std::string_view k, v;
    if (!readEntry(&in, &type, &k, &v)) return Status::corruption("bad data block: " + path_);
    out->push_back({type, std::string(k), std::string(v)});
  }
  return Status::ok();
}

Status Table::get(std::string_view key, LookupState* state, std::string* value) const {
  *state = LookupState::Absent;
  if (filter_ && !filter_->mayContain(key)) {
    filter_negatives_.fetch_add(1, std::memory_order_relaxed);
    return Status::ok();
  }
  auto it = std::lower_bound(index_.begin(), index_.end(), key,
                             [](const IndexEntry& e, std::string_view k) { return e.last_key < k; });
  if (it == index_.end()) return Status::ok();
  std::vector<BlockEntry> entries;
  if (Status s = readBlock(it->handle, &entries); !s.isOk()) return s;
  auto e = std::lower_bound(entries.begin(), entries.end(), key,
                            [](const BlockEntry& b, std::string_view k) { return b.key < k; });
  if (e == entries.end() || e->key != key) return Status::ok();
  if (e->type == ValueType::Deletion) {
    *state = LookupState::Deleted;
  } else {
    *state = LookupState::Found;
    *value = e->value;
  }
  return Status::ok();
}

namespace {

class TableIter final : public InternalIter {
 public:
  explicit TableIter(std::shared_ptr<const Table> t) : t_(std::move(t)), block_(t_->index().size()) {}

  bool valid() const override { return status_.isOk() && block_ < t_->index().size() && pos_ < entries_.size(); }
  void seekToFirst() override { load(0, 0); }
  void seek(std::string_view target) override {
    const auto& idx = t_->index();
    auto it = std::lower_bound(idx.begin(), idx.end(), target,
                               [](const Table::IndexEntry& e, std::string_view k) { return e.last_key < k; });
    if (!load(static_cast<std::size_t>(it - idx.begin()), 0)) return;
    auto e = std::lower_bound(entries_.begin(), entries_.end(), target,
                              [](const Table::BlockEntry& b, std::string_view k) { return b.key < k; });
    pos_ = static_cast<std::size_t>(e - entries_.begin());
  }
  void next() override {
    if (++pos_ >= entries_.size()) load(block_ + 1, 0);
  }
  std::string_view key() const override { return entries_[pos_].key; }
  std::string_view value() const override { return entries_[pos_].value; }
  ValueType type() const override { return entries_[pos_].type; }
  Status status() const override { return status_; }

 private:
  bool load(std::size_t block, std::size_t pos) {
    block_ = block;
    pos_ = pos;
    entries_.clear();
    if (block_ >= t_->index().size()) return false;
    Status s = t_->readBlock(t_->index()[block_].handle, &entries_);
    if (!s.isOk()) {
      status_ = s;
      return false;
    }
    return true;
  }

  std::shared_ptr<const Table> t_;
  std::size_t block_;
  std::size_t pos_ = 0;
  std::vector<Table::BlockEntry> entries_;
  Status status_;
};

}  // namespace

std::unique_ptr<InternalIter> Table::newIterator() const {
  return std::make_unique<TableIter>(shared_from_this());
}

}  // namespace strata
