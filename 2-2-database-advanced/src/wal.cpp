#include "wal.hpp"

#include <cstring>
#include <limits>

namespace kvdb {

namespace {

constexpr uint32_t kLogMagic = 0x4B56574Cu;
constexpr uint32_t kLogVersion = 1;
constexpr Lsn kFirstLsn = 8;  // LSN 0 means "never logged" in page headers

struct RecordHeader {
  uint32_t crc;
  uint32_t len;  // header plus body
  uint64_t start;
  uint8_t type;
  uint8_t pad[7];
};
static_assert(sizeof(RecordHeader) == Wal::kRecordHeaderSize, "record header size");

bool known_type(uint8_t t) {
  return t == static_cast<uint8_t>(RecordType::kPageImages) ||
         t == static_cast<uint8_t>(RecordType::kBatch);
}

}  // namespace

Wal::Wal(Env& env, std::string path) : env_(env), path_(std::move(path)) {
  const std::string tmp = path_ + ".tmp";
  if (env_.exists(tmp)) env_.remove(tmp);
  if (!env_.exists(path_)) {
    create_fresh(kFirstLsn);
    return;
  }
  // A process killed between the rename and the directory sync in create_fresh leaves a name that
  // a power cut can still take away.
  env_.sync_dir(path_);
  file_ = env_.open(path_);
  unsigned char h[kHeaderSize];
  if (file_->read_at(0, h, kHeaderSize) != kHeaderSize) throw DbError("log header missing: " + path_);
  uint32_t magic, version, crc;
  uint64_t base;
  std::memcpy(&magic, h, 4);
  std::memcpy(&version, h + 4, 4);
  std::memcpy(&base, h + 8, 8);
  std::memcpy(&crc, h + 16, 4);
  if (magic != kLogMagic || version != kLogVersion || crc != checksum32(h, 16)) {
    throw DbError("log header damaged: " + path_);
  }
  base_ = buf_start_ = next_ = written_ = base;
  durable_.store(base);
}

// The new file is written under a temporary name and renamed into place, so the header is
// complete and durable before anyone can see it.
void Wal::create_fresh(Lsn base) {
  const std::string tmp = path_ + ".tmp";
  if (env_.exists(tmp)) env_.remove(tmp);
  {
    std::unique_ptr<File> f = env_.open(tmp);
    unsigned char h[kHeaderSize] = {};
    std::memcpy(h, &kLogMagic, 4);
    std::memcpy(h + 4, &kLogVersion, 4);
    std::memcpy(h + 8, &base, 8);
    uint32_t crc = checksum32(h, 16);
    std::memcpy(h + 16, &crc, 4);
    f->write_at(0, h, kHeaderSize);
    f->sync();
  }
  env_.rename(tmp, path_);
  file_ = env_.open(path_);
  base_ = buf_start_ = next_ = written_ = base;
  bytes_.store(0, std::memory_order_relaxed);
  durable_.store(base, std::memory_order_release);
}

std::vector<LogRecord> Wal::read_intact_records() {
  std::lock_guard<std::mutex> io(io_mu_);
  std::lock_guard<std::mutex> lk(buf_mu_);
  const uint64_t size = file_->size();
  std::vector<unsigned char> all(size);
  if (size > 0 && file_->read_at(0, all.data(), size) != size) throw DbError("short read on log");

  std::vector<LogRecord> out;
  uint64_t pos = kHeaderSize;
  Lsn expect = base_;
  while (pos + sizeof(RecordHeader) <= size) {
    RecordHeader rh;
    std::memcpy(&rh, all.data() + pos, sizeof(rh));
    if (rh.len < sizeof(RecordHeader) || rh.len > size - pos) break;
    if (rh.start != expect || !known_type(rh.type)) break;
    if (checksum32(all.data() + pos + 4, rh.len - 4) != rh.crc) break;
    LogRecord rec;
    rec.start = expect;
    rec.end = expect + rh.len;
    rec.type = static_cast<RecordType>(rh.type);
    rec.body.assign(all.begin() + static_cast<std::ptrdiff_t>(pos + sizeof(RecordHeader)),
                    all.begin() + static_cast<std::ptrdiff_t>(pos + rh.len));
    out.push_back(std::move(rec));
    pos += rh.len;
    expect += rh.len;
  }
  if (size > pos) {
    std::vector<unsigned char> zeros(size - pos, 0);
    file_->write_at(pos, zeros.data(), zeros.size());
  }
  // A process killed before its fsync leaves records that can be read but are not durable yet.
  file_->sync();
  buf_.clear();
  buf_start_ = next_ = written_ = expect;
  bytes_.store(next_ - base_, std::memory_order_relaxed);
  durable_.store(expect, std::memory_order_release);
  return out;
}

Lsn Wal::append(RecordType type, size_t body_len, const std::function<void(unsigned char*)>& fill) {
  const size_t total = sizeof(RecordHeader) + body_len;
  if (total > std::numeric_limits<uint32_t>::max()) throw DbError("log record too large");
  Lsn end;
  bool flush;
  {
    std::lock_guard<std::mutex> lk(buf_mu_);
    const size_t at = buf_.size();
    buf_.resize(at + total);
    unsigned char* rec = buf_.data() + at;
    fill(rec + sizeof(RecordHeader));
    RecordHeader rh{};
    rh.len = static_cast<uint32_t>(total);
    rh.start = next_;
    rh.type = static_cast<uint8_t>(type);
    std::memcpy(rec, &rh, sizeof(rh));
    rh.crc = checksum32(rec + 4, total - 4);
    std::memcpy(rec, &rh.crc, sizeof(rh.crc));
    next_ += total;
    bytes_.store(next_ - base_, std::memory_order_relaxed);
    end = next_;
    flush = buf_.size() >= kFlushBytes;
  }
  if (flush) {
    std::unique_lock<std::mutex> io(io_mu_, std::try_to_lock);
    if (io.owns_lock() && !failed()) {
      try {
        write_buffered();
      } catch (const DbError&) {
        failed_.store(true, std::memory_order_release);
      }
    }
  }
  return end;
}

void Wal::write_buffered() {
  std::vector<unsigned char> chunk;
  Lsn start;
  {
    std::lock_guard<std::mutex> lk(buf_mu_);
    if (buf_.empty()) return;
    chunk.swap(buf_);
    buf_.swap(spare_);
    start = buf_start_;
    buf_start_ = next_;
  }
  file_->write_at(file_offset(start), chunk.data(), chunk.size());
  written_ = start + chunk.size();
  chunk.clear();
  std::lock_guard<std::mutex> lk(buf_mu_);
  if (spare_.capacity() < chunk.capacity()) spare_.swap(chunk);
}

void Wal::sync_until(Lsn upto) {
  if (durable_.load(std::memory_order_acquire) >= upto) return;
  std::lock_guard<std::mutex> io(io_mu_);
  if (durable_.load(std::memory_order_acquire) >= upto) return;
  if (failed()) throw DbError("the log stopped after a disk error: " + path_);
  try {
    write_buffered();
    file_->sync();
  } catch (...) {
    failed_.store(true, std::memory_order_release);
    throw;
  }
  syncs_.fetch_add(1, std::memory_order_relaxed);
  durable_.store(written_, std::memory_order_release);
}

void Wal::reset() {
  std::lock_guard<std::mutex> io(io_mu_);
  std::lock_guard<std::mutex> lk(buf_mu_);
  if (failed() || !buf_.empty() || durable_.load() != next_) throw DbError("log reset with records not yet durable");
  create_fresh(next_);
}

Lsn Wal::end_lsn() const {
  std::lock_guard<std::mutex> lk(buf_mu_);
  return next_;
}

}  // namespace kvdb
