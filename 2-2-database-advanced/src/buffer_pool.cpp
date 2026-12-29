#include "buffer_pool.hpp"

#include <chrono>
#include <cstring>
#include <thread>

#include "wal.hpp"

namespace kvdb {

BufferPool::BufferPool(File& file, size_t frames, size_t shards, int pin_wait_ms)
    : file_(file), pin_wait_ms_(pin_wait_ms) {
  if (shards == 0 || frames < shards) throw DbError("buffer pool needs at least one frame per shard");
  frames_.reserve(frames);
  for (size_t i = 0; i < frames; ++i) frames_.push_back(std::make_unique<Frame>());
  for (size_t i = 0; i < shards; ++i) shards_.push_back(std::make_unique<Shard>());
  for (size_t i = 0; i < frames; ++i) shards_[i % shards]->unused.push_back(frames_[i].get());
}

Frame* BufferPool::pin(PageId id) { return pin_impl(id, false); }
Frame* BufferPool::pin_new(PageId id) { return pin_impl(id, true); }

Frame* BufferPool::pin_impl(PageId id, bool fresh) {
  Shard& s = shard_of(id);
  std::chrono::steady_clock::time_point deadline{};  // set on the first wait only
  for (;;) {
    std::unique_lock<SpinMutex> lk(s.mu);
    auto it = s.table.find(id);
    if (it != s.table.end()) {
      Frame* f = it->second;
      if (f->in_lru) lru_unlink(s, f);
      ++f->pins;
      ++s.stats.hits;
      if (fresh) std::memset(f->data, 0, kPageSize);
      return f;
    }
    Frame* f = take_victim(s);
    if (f == nullptr) {
      lk.unlock();
      const auto now = std::chrono::steady_clock::now();
      if (deadline == std::chrono::steady_clock::time_point{}) {
        deadline = now + std::chrono::milliseconds(pin_wait_ms_);
      } else if (now > deadline) {
        throw DbError("buffer pool: every frame in the shard is pinned");
      }
      std::this_thread::yield();
      continue;
    }
    ++s.stats.misses;
    if (fresh) {
      std::memset(f->data, 0, kPageSize);
    } else {
      try {
        load(f, id);
      } catch (...) {
        s.unused.push_back(f);
        throw;
      }
      ++s.stats.page_reads;
    }
    f->page_id = id;
    f->pins = 1;
    f->dirty = false;
    s.table.emplace(id, f);
    return f;
  }
}

Frame* BufferPool::take_victim(Shard& s) {
  if (!s.unused.empty()) {
    Frame* f = s.unused.back();
    s.unused.pop_back();
    return f;
  }
  Frame* f = s.lru_tail;
  if (f == nullptr) return nullptr;
  if (f->dirty) write_back(s, f);  // may throw; the page then stays cached, dirty and evictable
  lru_unlink(s, f);
  s.table.erase(f->page_id);
  ++s.stats.evictions;
  return f;
}

// Called with the shard mutex held and the frame unpinned, so nobody else touches f->data.
void BufferPool::write_back(Shard& s, Frame* f) {
  alignas(64) unsigned char out[kPageSize];
  std::memcpy(out, f->data, kPageSize);
  PageHeader* h = hdr(out);
  if (wal_ != nullptr && h->lsn != 0) wal_->sync_until(h->lsn);
  h->checksum = checksum32(out + 4, kPageSize - 4);
  file_.write_at(static_cast<uint64_t>(f->page_id) * kPageSize, out, kPageSize);
  f->dirty = false;
  ++s.stats.page_writes;
}

void BufferPool::load(Frame* f, PageId id) {
  size_t n = file_.read_at(static_cast<uint64_t>(id) * kPageSize, f->data, kPageSize);
  if (n < kPageSize) std::memset(f->data + n, 0, kPageSize - n);
  if (all_zero(f->data)) return;  // never written
  const PageHeader* h = hdr(f->data);
  bool ok = h->checksum == checksum32(f->data + 4, kPageSize - 4) && h->self == id;
  if (ok) return;
  if (recovery_.load()) {
    std::memset(f->data, 0, kPageSize);
    std::lock_guard<std::mutex> lk(damaged_mu_);
    damaged_.insert(id);
    return;
  }
  throw DbError("page " + std::to_string(id) + " failed verification (torn or corrupt)");
}

void BufferPool::unpin(Frame* f, bool dirtied) {
  Shard& s = shard_of(f->page_id);
  std::lock_guard<SpinMutex> lk(s.mu);
  if (dirtied) f->dirty = true;
  if (--f->pins == 0) lru_push_front(s, f);
}

void BufferPool::mark_dirty(Frame* f) {
  Shard& s = shard_of(f->page_id);
  std::lock_guard<SpinMutex> lk(s.mu);
  f->dirty = true;
}

void BufferPool::lru_unlink(Shard& s, Frame* f) {
  (f->lru_prev ? f->lru_prev->lru_next : s.lru_head) = f->lru_next;
  (f->lru_next ? f->lru_next->lru_prev : s.lru_tail) = f->lru_prev;
  f->lru_prev = f->lru_next = nullptr;
  f->in_lru = false;
}

void BufferPool::lru_push_front(Shard& s, Frame* f) {
  f->lru_prev = nullptr;
  f->lru_next = s.lru_head;
  (s.lru_head ? s.lru_head->lru_prev : s.lru_tail) = f;
  s.lru_head = f;
  f->in_lru = true;
}

void BufferPool::flush_all() {
  for (auto& sp : shards_) {
    std::lock_guard<SpinMutex> lk(sp->mu);
    for (auto& kv : sp->table) {
      if (kv.second->dirty) write_back(*sp, kv.second);
    }
  }
  file_.sync();
}

std::set<PageId> BufferPool::damaged_pages() const {
  std::lock_guard<std::mutex> lk(damaged_mu_);
  return damaged_;
}

bool BufferPool::resident(PageId id) {
  Shard& s = shard_of(id);
  std::lock_guard<SpinMutex> lk(s.mu);
  return s.table.count(id) != 0;
}

PoolStats BufferPool::stats() const {
  PoolStats total;
  for (auto& sp : shards_) {
    std::lock_guard<SpinMutex> lk(sp->mu);
    total.hits += sp->stats.hits;
    total.misses += sp->stats.misses;
    total.evictions += sp->stats.evictions;
    total.page_writes += sp->stats.page_writes;
    total.page_reads += sp->stats.page_reads;
  }
  return total;
}

}  // namespace kvdb
