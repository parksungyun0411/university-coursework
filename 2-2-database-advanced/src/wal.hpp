// Write-ahead log: an append-only file of checksummed records.
//
// File layout: a 32-byte header holding the LSN of the first record, then records back to back.
// A record is {crc, len, start LSN, type} followed by its body; the CRC covers everything after
// the crc field, so a torn or missing record ends the readable part of the log.
#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "env.hpp"

namespace kvdb {

enum class RecordType : uint8_t {
  kPageImages = 1,  // after-images of every page one tree operation changed
  kBatch = 2,       // the operations of a committed write batch
};

struct LogRecord {
  Lsn start;
  Lsn end;
  RecordType type;
  std::vector<unsigned char> body;
};

class Wal {
 public:
  // Opens the log at path, or creates an empty one. A leftover "<path>.tmp" from an
  // interrupted reset is removed.
  Wal(Env& env, std::string path);

  // Reads the intact records from the start of the log. Reading stops at the first damaged or
  // missing record; the bytes after it are zeroed so later appends never sit in front of stale
  // data, and new records continue from there. The records returned are durable.
  std::vector<LogRecord> read_intact_records();

  // Appends a record whose body is body_len bytes; fill writes the body in place.
  // Returns the record's end LSN. A disk error while handing a full buffer to the file does not
  // surface here (the caller has already changed its pages) but through failed().
  Lsn append(RecordType type, size_t body_len, const std::function<void(unsigned char*)>& fill);

  // Returns once every record ending at or before `upto` is durable. Callers that arrive while
  // another thread is in fsync are covered by the next fsync (group commit).
  //
  // After a failed write or fsync nobody knows which bytes reached the disk, and a later fsync
  // can succeed without them. So the first error is final: this call and reset() throw from then
  // on, and the log has to be opened again.
  void sync_until(Lsn upto);
  bool failed() const { return failed_.load(std::memory_order_acquire); }

  // Replaces the log with an empty one that continues at end_lsn(). The caller must have made
  // the log durable and written every page it describes to the data file.
  void reset();
  // True once a checkpoint has replaced the first log: what came before is only in the data file.
  bool was_reset() const { return base_ != kFirstLsn; }

  Lsn end_lsn() const;
  Lsn durable_lsn() const { return durable_.load(std::memory_order_acquire); }
  // Read after every write, so it does not take buf_mu_.
  uint64_t bytes_since_reset() const { return bytes_.load(std::memory_order_relaxed); }
  uint64_t sync_count() const { return syncs_.load(std::memory_order_relaxed); }

  static constexpr size_t kRecordHeaderSize = 24;

 private:
  static constexpr Lsn kFirstLsn = 8;  // LSN 0 means "never logged" in page headers
  void create_fresh(Lsn base);
  void write_buffered();  // caller holds io_mu_
  uint64_t file_offset(Lsn lsn) const { return kHeaderSize + (lsn - base_); }

  static constexpr size_t kHeaderSize = 32;
  static constexpr size_t kFlushBytes = size_t{1} << 20;

  Env& env_;
  std::string path_;
  std::unique_ptr<File> file_;

  std::mutex io_mu_;           // file writes, fsync and reset; taken before buf_mu_
  mutable std::mutex buf_mu_;  // buf_, spare_, buf_start_, next_
  std::vector<unsigned char> buf_;
  std::vector<unsigned char> spare_;
  Lsn buf_start_ = 0;  // LSN of buf_[0]
  Lsn next_ = 0;       // where the next record starts
  Lsn base_ = 0;       // LSN of the first byte after the file header
  Lsn written_ = 0;    // handed to the file (not necessarily durable); guarded by io_mu_
  std::atomic<Lsn> durable_{0};
  std::atomic<uint64_t> bytes_{0};  // next_ - base_
  std::atomic<uint64_t> syncs_{0};
  std::atomic<bool> failed_{false};
};

}  // namespace kvdb
