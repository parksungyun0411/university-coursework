// B+Tree of uint64 keys and uint64 values stored in buffer-pool pages.
//
// Concurrency uses latch coupling. Readers take shared latches from the anchor page down and
// let go of a parent once the child is latched. Writers first try an optimistic pass (shared
// latches on inner nodes, an exclusive latch on the leaf) and fall back to a pessimistic pass
// that keeps exclusive latches on every node that might change.
//
// Every operation that changes pages appends one log record holding the after-images of all
// pages it changed, while it still holds their exclusive latches. The record is the unit of
// atomicity: recovery either replays all of an operation or none of it.
#pragma once

#include <atomic>
#include <vector>

#include "buffer_pool.hpp"
#include "wal.hpp"

namespace kvdb {

struct KeyValue {
  uint64_t key;
  uint64_t value;
  bool operator==(const KeyValue& o) const { return key == o.key && value == o.value; }
};

// Identifies a step of a write batch so recovery can tell which steps already ran.
// batch == 0 means the operation stands alone and its own log record commits it.
struct OpTag {
  Lsn batch = 0;
  uint32_t index = 0;
};

struct TreeShape {
  size_t height = 0;
  size_t entries = 0;
  size_t leaves = 0;
  size_t inner_nodes = 0;
  size_t free_pages = 0;
  size_t page_count = 0;
};

struct TreeCounters {
  uint64_t pessimistic_writes = 0;  // optimistic pass gave up
  uint64_t sibling_retries = 0;     // left sibling was busy, pessimistic delete started over
};

class BPlusTree {
 public:
  BPlusTree(BufferPool& pool, Wal& wal) : pool_(pool), wal_(wal) {}
  ~BPlusTree();
  BPlusTree(const BPlusTree&) = delete;
  BPlusTree& operator=(const BPlusTree&) = delete;

  // Creates the meta page, the anchor page and an empty root leaf in one logged operation.
  void format(uint16_t leaf_max, uint16_t inner_max);
  // Loads the fan-out settings stored in the meta page and pins the anchor and root pages for
  // as long as the tree lives.
  void load_settings();

  bool get(uint64_t key, uint64_t* value);
  // put and erase return the LSN that has to be durable before the caller may be told the result:
  // the end of the record they logged or, when nothing changed, of the last record behind the
  // leaf they looked at. An I/O error is thrown before any page has been changed.
  Lsn put(uint64_t key, uint64_t value, OpTag tag);
  Lsn erase(uint64_t key, OpTag tag, bool* existed);
  // Appends up to limit pairs with lo <= key <= hi to out, in key order.
  void scan(uint64_t lo, uint64_t hi, size_t limit, std::vector<KeyValue>* out);

  // Walks the tree and the free list and throws DbError at the first broken invariant:
  // key order and bounds, node fill limits, equal leaf depth, the leaf chain, and that every
  // page is used exactly once. Must not run alongside writers.
  TreeShape check();

  TreeCounters counters() const;
  uint16_t leaf_max() const { return leaf_max_; }
  uint16_t inner_max() const { return inner_max_; }

 private:
  class Op;
  struct Step;

  Frame* descend_shared(Op& op, uint64_t key);
  Frame* descend_for_leaf_update(Op& op, uint64_t key, bool* leaf_is_root);
  Lsn put_pessimistic(uint64_t key, uint64_t value, OpTag tag);
  Lsn erase_pessimistic(uint64_t key, OpTag tag, bool* existed);
  void rebalance(Op& op, Frame* parent, const Step& step, std::vector<Frame*>* freed);
  std::vector<Frame*> allocate(Op& op, size_t n);
  void release_page(Op& op, Frame* f);
  bool has_room(const Frame* f) const;
  bool survives_removal(const Frame* f, bool is_root) const;
  bool underfull(const Frame* f) const;
  void check_node(PageId id, uint16_t level, bool is_root, bool has_lo, uint64_t lo, bool has_hi,
                  uint64_t hi, std::vector<bool>* seen, std::vector<PageId>* leaves,
                  TreeShape* shape);

  BufferPool& pool_;
  Wal& wal_;
  // Always pinned. root_frame_ is read under the anchor latch and changed under it exclusively.
  Frame* anchor_frame_ = nullptr;
  Frame* root_frame_ = nullptr;
  uint16_t leaf_max_ = 0;
  uint16_t inner_max_ = 0;
  uint16_t leaf_min_ = 0;
  uint16_t inner_min_ = 0;
  std::atomic<uint64_t> pessimistic_writes_{0};
  std::atomic<uint64_t> sibling_retries_{0};
};

}  // namespace kvdb
