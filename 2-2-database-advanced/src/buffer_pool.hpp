// Fixed-size page cache over the data file.
//
// Frames are split into shards by page id; each shard has its own mutex, page table and LRU
// list, so threads touching different pages rarely meet on one lock. A page leaves memory only
// when its pin count is zero. Before a dirty page is written back, the log is made durable up to
// the page's LSN (the write-ahead rule).
#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <set>
#include <unordered_map>
#include <vector>

#include "env.hpp"
#include "latch.hpp"
#include "layout.hpp"

namespace kvdb {

class Wal;

struct Frame {
  alignas(64) unsigned char data[kPageSize];
  Latch latch;  // protects data; held only while pinned
  // Guarded by the owning shard's mutex.
  PageId page_id = 0;
  int pins = 0;
  bool dirty = false;
  bool in_lru = false;
  Frame* lru_prev = nullptr;  // towards the most recently used end
  Frame* lru_next = nullptr;
};

struct PoolStats {
  uint64_t hits = 0;
  uint64_t misses = 0;
  uint64_t evictions = 0;
  uint64_t page_writes = 0;
  uint64_t page_reads = 0;
};

class BufferPool {
 public:
  // pin_wait_ms: how long pin() keeps retrying when every frame of a shard is pinned.
  BufferPool(File& file, size_t frames, size_t shards, int pin_wait_ms = 5000);

  void attach_wal(Wal* wal) { wal_ = wal; }

  // Returns the frame holding page id, reading it from disk on a miss. Throws DbError if the
  // page on disk fails its checksum (outside recovery mode).
  Frame* pin(PageId id);
  // For a page id that has never held data: returns a zero-filled frame without reading.
  Frame* pin_new(PageId id);
  void unpin(Frame* f, bool dirtied);
  // Marks a frame dirty that the caller keeps pinned.
  void mark_dirty(Frame* f);

  // Writes every dirty page and syncs the data file.
  void flush_all();

  // In recovery mode a page that fails verification comes back zero-filled instead of
  // throwing, and its id is remembered; redo is expected to overwrite it.
  void set_recovery_mode(bool on) { recovery_.store(on); }
  std::set<PageId> damaged_pages() const;

  bool resident(PageId id);
  PoolStats stats() const;
  size_t frame_count() const { return frames_.size(); }

 private:
  struct Shard {
    SpinMutex mu;
    std::unordered_map<PageId, Frame*> table;
    // Unpinned resident frames, linked through the frames themselves.
    Frame* lru_head = nullptr;  // most recently used
    Frame* lru_tail = nullptr;  // next victim
    std::vector<Frame*> unused;
    PoolStats stats;
  };

  Shard& shard_of(PageId id) { return *shards_[id % shards_.size()]; }
  Frame* pin_impl(PageId id, bool fresh);
  Frame* take_victim(Shard& s);  // caller holds s.mu
  static void lru_unlink(Shard& s, Frame* f);
  static void lru_push_front(Shard& s, Frame* f);
  void write_back(Shard& s, Frame* f);
  void load(Frame* f, PageId id);

  File& file_;
  Wal* wal_ = nullptr;
  int pin_wait_ms_;
  std::vector<std::unique_ptr<Frame>> frames_;
  std::vector<std::unique_ptr<Shard>> shards_;
  std::atomic<bool> recovery_{false};
  mutable std::mutex damaged_mu_;
  std::set<PageId> damaged_;
};

}  // namespace kvdb
