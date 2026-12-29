#include "bplus_tree.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace kvdb {

namespace {

// Page-image record body: batch LSN (8), step index (4), image count (4), then for each image
// page id (4), length (4) and that many leading bytes of the page.
constexpr size_t kImagesHeader = 16;

uint16_t count_of(const unsigned char* p) { return hdr(p)->count; }

// First entry whose key is >= key.
uint16_t lower_slot(const unsigned char* p, uint64_t key) {
  const Entry* e = slots(p);
  uint16_t lo = 0, hi = count_of(p);
  while (lo < hi) {
    uint16_t mid = static_cast<uint16_t>((lo + hi) / 2);
    if (e[mid].key < key) lo = static_cast<uint16_t>(mid + 1);
    else hi = mid;
  }
  return lo;
}

// Child to follow in an inner node: the number of separators <= key.
uint16_t route(const unsigned char* p, uint64_t key) {
  const Entry* e = slots(p);
  uint16_t lo = 0, hi = count_of(p);
  while (lo < hi) {
    uint16_t mid = static_cast<uint16_t>((lo + hi) / 2);
    if (e[mid].key <= key) lo = static_cast<uint16_t>(mid + 1);
    else hi = mid;
  }
  return lo;
}

PageId child(const unsigned char* p, uint16_t slot) {
  return slot == 0 ? hdr(p)->link : static_cast<PageId>(slots(p)[slot - 1].value);
}

void insert_at(unsigned char* p, uint16_t pos, uint64_t key, uint64_t value) {
  Entry* e = slots(p);
  uint16_t n = count_of(p);
  std::memmove(e + pos + 1, e + pos, (n - pos) * sizeof(Entry));
  e[pos] = Entry{key, value};
  hdr(p)->count = static_cast<uint16_t>(n + 1);
}

void remove_at(unsigned char* p, uint16_t pos) {
  Entry* e = slots(p);
  uint16_t n = count_of(p);
  std::memmove(e + pos, e + pos + 1, (n - pos - 1) * sizeof(Entry));
  e[n - 1] = Entry{0, 0};
  hdr(p)->count = static_cast<uint16_t>(n - 1);
}

void set_leaf_entries(unsigned char* p, const Entry* src, size_t n) {
  size_t old = count_of(p);
  std::memcpy(slots(p), src, n * sizeof(Entry));
  if (old > n) std::memset(slots(p) + n, 0, (old - n) * sizeof(Entry));
  hdr(p)->count = static_cast<uint16_t>(n);
}

// Writes copies of all of the node's separators to keys and its children to kids.
// Returns the number of separators (kids gets one more).
size_t unpack_inner(const unsigned char* p, uint64_t* keys, PageId* kids) {
  size_t n = count_of(p);
  kids[0] = hdr(p)->link;
  for (size_t i = 0; i < n; ++i) {
    keys[i] = slots(p)[i].key;
    kids[i + 1] = static_cast<PageId>(slots(p)[i].value);
  }
  return n;
}

// Makes the node hold separators keys[0..n) and children kids[0..n].
void pack_inner(unsigned char* p, const uint64_t* keys, const PageId* kids, size_t n) {
  size_t old = count_of(p);
  hdr(p)->link = kids[0];
  for (size_t i = 0; i < n; ++i) slots(p)[i] = Entry{keys[i], kids[i + 1]};
  if (old > n) std::memset(slots(p) + n, 0, (old - n) * sizeof(Entry));
  hdr(p)->count = static_cast<uint16_t>(n);
}

void init_page(unsigned char* p, PageId id, uint16_t kind, uint16_t level) {
  std::memset(p, 0, kPageSize);
  hdr(p)->self = id;
  hdr(p)->kind = kind;
  hdr(p)->level = level;
}

void pause_before_retry(int attempt) {
  if (attempt < 16) std::this_thread::yield();
  else std::this_thread::sleep_for(std::chrono::microseconds(50));
}

constexpr uint16_t kLeaf = static_cast<uint16_t>(PageKind::kLeaf);
constexpr uint16_t kInner = static_cast<uint16_t>(PageKind::kInner);

}  // namespace

// Latches and pins taken by one tree operation, plus which of those pages it changed.
class BPlusTree::Op {
 public:
  explicit Op(BufferPool& pool) : pool_(pool) {
    // Reuse this thread's buffer so a plain lookup does not allocate.
    if (!spare_taken_) {
      held_.swap(spare_);
      spare_taken_ = owns_spare_ = true;
    }
  }
  Op(const Op&) = delete;
  Op& operator=(const Op&) = delete;

  ~Op() {
    for (const Held& h : held_) {
      if (h.changed) {
        // A changed page that is released without its log record would leave memory and the
        // log out of step. This only happens if an exception escapes mid-update.
        std::fprintf(stderr, "kvdb: operation stopped after changing page %u, aborting\n",
                     static_cast<unsigned>(h.f->page_id));
        std::abort();
      }
    }
    release_all();
    if (owns_spare_) {
      spare_.swap(held_);
      spare_taken_ = false;
    }
  }

  Frame* latch(PageId id, bool exclusive) {
    Frame* f = pool_.pin(id);
    if (exclusive) f->latch.lock();
    else f->latch.lock_shared();
    held_.push_back(Held{f, exclusive, false, true});
    return f;
  }

  // Latches a frame the tree keeps pinned (the anchor and the current root): no buffer-pool
  // lookup, so the hottest pages never touch a shard lock.
  Frame* latch_resident(Frame* f, bool exclusive) {
    if (exclusive) f->latch.lock();
    else f->latch.lock_shared();
    held_.push_back(Held{f, exclusive, false, false});
    return f;
  }

  Frame* try_latch_exclusive(PageId id) {
    Frame* f = pool_.pin(id);
    if (!f->latch.try_lock()) {
      pool_.unpin(f, false);
      return nullptr;
    }
    held_.push_back(Held{f, true, false, true});
    return f;
  }

  Frame* latch_new(PageId id) {
    Frame* f = pool_.pin_new(id);
    f->latch.lock();
    held_.push_back(Held{f, true, false, true});
    return f;
  }

  // Lets go of everything acquired before f (the ancestors of a node that is now known safe).
  void release_before(const Frame* f) {
    size_t i = 0;
    while (held_[i].f != f) ++i;
    for (size_t j = 0; j < i; ++j) unlatch(held_[j], false);
    held_.erase(held_.begin(), held_.begin() + static_cast<std::ptrdiff_t>(i));
  }

  void release_all() {
    for (Held& h : held_) unlatch(h, false);
    held_.clear();
    meta_ = nullptr;
  }

  void touch(const Frame* f) {
    for (Held& h : held_) {
      if (h.f == f) {
        h.changed = true;
        return;
      }
    }
    std::fprintf(stderr, "kvdb: changed a page that is not latched\n");
    std::abort();
  }

  // The meta page is latched last (after every tree page this operation waits for), so holding
  // it cannot close a wait cycle.
  Frame* meta() {
    if (meta_ == nullptr) meta_ = latch(kMetaPageId, true);
    return meta_;
  }

  // Logs the after-images of the changed pages, stamps them with the record's LSN, then
  // releases every latch. Step records of a batch are logged even when nothing changed, so
  // recovery knows the step ran. Without a record, returns the newest LSN among the latched
  // pages: the result depends on that record, which may not be durable yet.
  Lsn commit(Wal& wal, OpTag tag) {
    uint32_t images = 0;
    size_t body = kImagesHeader;
    for (const Held& h : held_) {
      if (h.changed) {
        ++images;
        body += 8 + used_bytes(h.f->data);
      }
    }
    Lsn end = 0;
    if (images > 0 || tag.batch != 0) {
      end = wal.append(RecordType::kPageImages, body, [&](unsigned char* out) {
        std::memcpy(out, &tag.batch, 8);
        std::memcpy(out + 8, &tag.index, 4);
        std::memcpy(out + 12, &images, 4);
        unsigned char* w = out + kImagesHeader;
        for (const Held& h : held_) {
          if (!h.changed) continue;
          uint32_t id = h.f->page_id;
          uint32_t len = static_cast<uint32_t>(used_bytes(h.f->data));
          std::memcpy(w, &id, 4);
          std::memcpy(w + 4, &len, 4);
          std::memcpy(w + 8, h.f->data, len);
          w += 8 + len;
        }
      });
      for (const Held& h : held_) {
        if (h.changed) hdr(h.f->data)->lsn = end;
      }
    } else {
      for (const Held& h : held_) end = std::max(end, hdr(h.f->data)->lsn);
    }
    for (Held& h : held_) unlatch(h, true);
    held_.clear();
    meta_ = nullptr;
    return end;
  }

 private:
  struct Held {
    Frame* f;
    bool exclusive;
    bool changed;
    bool pinned;  // pinned by this operation (false for the tree's resident frames)
  };

  void unlatch(Held& h, bool logged) {
    // A resident frame has no pin of this operation to keep it in place once the latch is gone.
    if (!h.pinned && logged && h.changed) pool_.mark_dirty(h.f);
    if (h.exclusive) h.f->latch.unlock();
    else h.f->latch.unlock_shared();
    if (h.pinned) pool_.unpin(h.f, logged && h.changed);
    h.changed = false;
  }

  BufferPool& pool_;
  std::vector<Held> held_;
  Frame* meta_ = nullptr;
  bool owns_spare_ = false;
  static thread_local std::vector<Held> spare_;
  static thread_local bool spare_taken_;
};

thread_local std::vector<BPlusTree::Op::Held> BPlusTree::Op::spare_;
thread_local bool BPlusTree::Op::spare_taken_ = false;

// One level of a pessimistic delete: the node, the slot its parent reached it through, and the
// sibling latched up front in case the node underflows.
struct BPlusTree::Step {
  Frame* node;
  uint16_t slot;
  Frame* sibling;
  bool sibling_is_right;
};

void BPlusTree::format(uint16_t leaf_max, uint16_t inner_max) {
  Op op(pool_);
  Frame* m = op.latch_new(kMetaPageId);
  init_page(m->data, kMetaPageId, static_cast<uint16_t>(PageKind::kMeta), 0);
  MetaBody* mb = meta_of(m->data);
  mb->magic = kMetaMagic;
  mb->version = kFormatVersion;
  mb->page_size = kPageSize;
  mb->leaf_max = leaf_max;
  mb->inner_max = inner_max;
  mb->page_count = 3;
  mb->free_head = kNoPage;
  Frame* a = op.latch_new(kAnchorPageId);
  init_page(a->data, kAnchorPageId, static_cast<uint16_t>(PageKind::kAnchor), 0);
  anchor_of(a->data)->root = 2;
  anchor_of(a->data)->root_level = 0;
  Frame* r = op.latch_new(2);
  init_page(r->data, 2, kLeaf, 0);
  op.touch(m);
  op.touch(a);
  op.touch(r);
  op.commit(wal_, OpTag{});
  load_settings();
}

void BPlusTree::load_settings() {
  Frame* m = pool_.pin(kMetaPageId);
  MetaBody mb = *meta_of(m->data);
  PageKind kind = kind_of(m->data);
  pool_.unpin(m, false);
  if (kind != PageKind::kMeta || mb.magic != kMetaMagic || mb.version != kFormatVersion ||
      mb.page_size != kPageSize) {
    throw DbError("meta page is not a kvdb meta page");
  }
  if (mb.leaf_max < 4 || mb.leaf_max > kMaxEntries || mb.inner_max < 4 || mb.inner_max > kMaxEntries) {
    throw DbError("meta page has invalid fan-out settings");
  }
  leaf_max_ = mb.leaf_max;
  inner_max_ = mb.inner_max;
  leaf_min_ = static_cast<uint16_t>(leaf_max_ / 2);
  inner_min_ = static_cast<uint16_t>(inner_max_ / 2);
  if (anchor_frame_ == nullptr) {
    anchor_frame_ = pool_.pin(kAnchorPageId);
    root_frame_ = pool_.pin(anchor_of(anchor_frame_->data)->root);
  }
}

BPlusTree::~BPlusTree() {
  if (anchor_frame_ != nullptr) {
    pool_.unpin(root_frame_, false);
    pool_.unpin(anchor_frame_, false);
  }
}

bool BPlusTree::has_room(const Frame* f) const {
  return count_of(f->data) < (hdr(f->data)->kind == kLeaf ? leaf_max_ : inner_max_);
}

bool BPlusTree::survives_removal(const Frame* f, bool is_root) const {
  if (hdr(f->data)->kind == kLeaf) return is_root || count_of(f->data) > leaf_min_;
  return count_of(f->data) > (is_root ? 1 : inner_min_);
}

bool BPlusTree::underfull(const Frame* f) const {
  return count_of(f->data) < (hdr(f->data)->kind == kLeaf ? leaf_min_ : inner_min_);
}

Frame* BPlusTree::descend_shared(Op& op, uint64_t key) {
  op.latch_resident(anchor_frame_, false);
  Frame* cur = op.latch_resident(root_frame_, false);
  op.release_before(cur);
  while (hdr(cur->data)->kind == kInner) {
    Frame* next = op.latch(child(cur->data, route(cur->data, key)), false);
    op.release_before(next);
    cur = next;
  }
  if (hdr(cur->data)->kind != kLeaf) throw DbError("descent reached a page that is not a leaf");
  return cur;
}

Frame* BPlusTree::descend_for_leaf_update(Op& op, uint64_t key, bool* leaf_is_root) {
  Frame* a = op.latch_resident(anchor_frame_, false);
  bool exclusive = anchor_of(a->data)->root_level == 0;
  Frame* cur = op.latch_resident(root_frame_, exclusive);
  op.release_before(cur);
  *leaf_is_root = exclusive;
  while (hdr(cur->data)->kind == kInner) {
    exclusive = hdr(cur->data)->level == 1;
    Frame* next = op.latch(child(cur->data, route(cur->data, key)), exclusive);
    op.release_before(next);
    cur = next;
  }
  if (hdr(cur->data)->kind != kLeaf || !exclusive) {
    throw DbError("descent reached a page that is not a leaf");
  }
  return cur;
}

bool BPlusTree::get(uint64_t key, uint64_t* value) {
  Op op(pool_);
  Frame* leaf = descend_shared(op, key);
  const unsigned char* p = leaf->data;
  uint16_t pos = lower_slot(p, key);
  bool found = pos < count_of(p) && slots(p)[pos].key == key;
  if (found && value != nullptr) *value = slots(p)[pos].value;
  return found;
}

void BPlusTree::scan(uint64_t lo, uint64_t hi, size_t limit, std::vector<KeyValue>* out) {
  if (lo > hi || limit == 0) return;
  Op op(pool_);
  Frame* f = descend_shared(op, lo);
  uint16_t pos = lower_slot(f->data, lo);
  size_t taken = 0;
  for (;;) {
    const unsigned char* p = f->data;
    for (uint16_t n = count_of(p); pos < n; ++pos) {
      const Entry& e = slots(p)[pos];
      if (e.key > hi) return;
      out->push_back(KeyValue{e.key, e.value});
      if (++taken == limit) return;
    }
    PageId next = hdr(p)->link;
    if (next == kNoPage) return;
    Frame* nf = op.latch(next, false);  // leaves are always latched left to right
    op.release_before(nf);
    f = nf;
    pos = 0;
  }
}

Lsn BPlusTree::put(uint64_t key, uint64_t value, OpTag tag) {
  {
    Op op(pool_);
    bool is_root;
    Frame* leaf = descend_for_leaf_update(op, key, &is_root);
    unsigned char* p = leaf->data;
    uint16_t pos = lower_slot(p, key);
    if (pos < count_of(p) && slots(p)[pos].key == key) {
      if (slots(p)[pos].value != value) {
        slots(p)[pos].value = value;
        op.touch(leaf);
      }
      return op.commit(wal_, tag);
    }
    if (count_of(p) < leaf_max_) {
      insert_at(p, pos, key, value);
      op.touch(leaf);
      return op.commit(wal_, tag);
    }
  }
  pessimistic_writes_.fetch_add(1, std::memory_order_relaxed);
  return put_pessimistic(key, value, tag);
}

Lsn BPlusTree::put_pessimistic(uint64_t key, uint64_t value, OpTag tag) {
  Op op(pool_);
  Frame* anchor = op.latch_resident(anchor_frame_, true);
  Frame* cur = op.latch_resident(root_frame_, true);
  Frame* retired_root = nullptr;
  // path[0] is the lowest node known not to split (or the root); via[i] is the slot taken
  // from path[i] to path[i + 1].
  std::vector<Frame*> path{cur};
  std::vector<uint16_t> via;
  if (has_room(cur)) {
    op.release_before(cur);
    anchor = nullptr;
  }
  while (hdr(cur->data)->kind == kInner) {
    uint16_t slot = route(cur->data, key);
    Frame* next = op.latch(child(cur->data, slot), true);
    if (has_room(next)) {
      op.release_before(next);
      anchor = nullptr;
      path.assign(1, next);
      via.clear();
    } else {
      via.push_back(slot);
      path.push_back(next);
    }
    cur = next;
  }

  unsigned char* p = cur->data;
  uint16_t pos = lower_slot(p, key);
  if (pos < count_of(p) && slots(p)[pos].key == key) {
    if (slots(p)[pos].value != value) {
      slots(p)[pos].value = value;
      op.touch(cur);
    }
    return op.commit(wal_, tag);
  }
  if (count_of(p) < leaf_max_) {
    insert_at(p, pos, key, value);
    op.touch(cur);
    return op.commit(wal_, tag);
  }

  // Every node on the path splits, except a path[0] with room. A full root (the anchor is still
  // latched) splits too and gets a new root above it. Latch all new pages before changing any.
  std::vector<Frame*> fresh = allocate(op, anchor != nullptr ? path.size() + 1 : path.size() - 1);
  auto new_node = [&fresh](uint16_t kind, uint16_t level) {
    Frame* f = fresh.back();
    fresh.pop_back();
    init_page(f->data, f->page_id, kind, level);
    return f;
  };

  // The leaf is full: share leaf_max + 1 entries between it and a new right neighbour.
  Entry all[kMaxEntries + 1];
  size_t n = count_of(p);
  std::memcpy(all, slots(p), pos * sizeof(Entry));
  all[pos] = Entry{key, value};
  std::memcpy(all + pos + 1, slots(p) + pos, (n - pos) * sizeof(Entry));
  ++n;
  Frame* right = new_node(kLeaf, 0);
  size_t keep = (n + 1) / 2;
  set_leaf_entries(p, all, keep);
  set_leaf_entries(right->data, all + keep, n - keep);
  hdr(right->data)->link = hdr(p)->link;
  hdr(p)->link = right->page_id;
  op.touch(cur);
  uint64_t sep = all[keep].key;
  PageId new_child = right->page_id;

  // Carry the separator up until a node has room for it.
  for (int i = static_cast<int>(path.size()) - 2;; --i) {
    if (i < 0) {
      if (anchor == nullptr) {
        std::fprintf(stderr, "kvdb: root split without the anchor latch\n");
        std::abort();
      }
      Frame* old_root = path[0];
      Frame* root = new_node(kInner, static_cast<uint16_t>(hdr(old_root->data)->level + 1));
      hdr(root->data)->link = old_root->page_id;
      slots(root->data)[0] = Entry{sep, new_child};
      hdr(root->data)->count = 1;
      anchor_of(anchor->data)->root = root->page_id;
      anchor_of(anchor->data)->root_level = hdr(root->data)->level;
      op.touch(anchor);
      pool_.pin(root->page_id);  // the tree's own pin on the new root
      retired_root = root_frame_;
      root_frame_ = root;
      break;
    }
    Frame* parent = path[static_cast<size_t>(i)];
    unsigned char* q = parent->data;
    uint16_t slot = via[static_cast<size_t>(i)];
    if (count_of(q) < inner_max_) {
      insert_at(q, slot, sep, new_child);
      op.touch(parent);
      break;
    }
    uint64_t keys[kMaxEntries + 1];
    PageId kids[kMaxEntries + 2];
    size_t m = unpack_inner(q, keys, kids);
    std::memmove(keys + slot + 1, keys + slot, (m - slot) * sizeof(uint64_t));
    keys[slot] = sep;
    std::memmove(kids + slot + 2, kids + slot + 1, (m - slot) * sizeof(PageId));
    kids[slot + 1] = new_child;
    ++m;
    Frame* sib = new_node(kInner, hdr(q)->level);
    size_t left_keys = m / 2;  // keys[left_keys] moves up
    pack_inner(q, keys, kids, left_keys);
    pack_inner(sib->data, keys + left_keys + 1, kids + left_keys + 1, m - left_keys - 1);
    op.touch(parent);
    sep = keys[left_keys];
    new_child = sib->page_id;
  }
  Lsn end = op.commit(wal_, tag);
  if (retired_root != nullptr) pool_.unpin(retired_root, false);  // logged, so it may leave now
  return end;
}

Lsn BPlusTree::erase(uint64_t key, OpTag tag, bool* existed) {
  {
    Op op(pool_);
    bool is_root;
    Frame* leaf = descend_for_leaf_update(op, key, &is_root);
    unsigned char* p = leaf->data;
    uint16_t pos = lower_slot(p, key);
    if (pos >= count_of(p) || slots(p)[pos].key != key) {
      *existed = false;
      return op.commit(wal_, tag);
    }
    if (is_root || count_of(p) > leaf_min_) {
      remove_at(p, pos);
      op.touch(leaf);
      *existed = true;
      return op.commit(wal_, tag);
    }
  }
  pessimistic_writes_.fetch_add(1, std::memory_order_relaxed);
  return erase_pessimistic(key, tag, existed);
}

Lsn BPlusTree::erase_pessimistic(uint64_t key, OpTag tag, bool* existed) {
  for (int attempt = 0;; ++attempt) {
    if (attempt > 0) pause_before_retry(attempt);
    Op op(pool_);
    Frame* anchor = op.latch_resident(anchor_frame_, true);
    Frame* root = op.latch_resident(root_frame_, true);
    std::vector<Step> path{Step{root, 0, nullptr, false}};
    if (survives_removal(root, true)) {
      op.release_before(root);
      anchor = nullptr;
    }
    Frame* cur = root;
    bool busy = false;
    while (hdr(cur->data)->kind == kInner) {
      uint16_t slot = route(cur->data, key);
      Frame* next = op.latch(child(cur->data, slot), true);
      if (survives_removal(next, false)) {
        op.release_before(next);
        anchor = nullptr;
        path.assign(1, Step{next, slot, nullptr, false});
      } else {
        // next may underflow, so latch the sibling it would borrow from or merge with now,
        // before anything changes. Right siblings are latched normally; a left sibling is only
        // tried, because a range scan may hold it while waiting for next.
        Step st{next, slot, nullptr, true};
        if (slot < count_of(cur->data)) {
          st.sibling = op.latch(child(cur->data, static_cast<uint16_t>(slot + 1)), true);
        } else {
          st.sibling_is_right = false;
          st.sibling = op.try_latch_exclusive(child(cur->data, static_cast<uint16_t>(slot - 1)));
          if (st.sibling == nullptr) {
            busy = true;
            break;
          }
        }
        path.push_back(st);
      }
      cur = next;
    }
    if (busy) {
      sibling_retries_.fetch_add(1, std::memory_order_relaxed);
      continue;  // nothing has changed yet; ~Op releases the latches
    }

    unsigned char* p = cur->data;
    uint16_t pos = lower_slot(p, key);
    if (pos >= count_of(p) || slots(p)[pos].key != key) {
      *existed = false;
      return op.commit(wal_, tag);
    }
    if (path.size() > 1) op.meta();  // a merge below frees pages; latch now, while failing is safe
    remove_at(p, pos);
    op.touch(cur);
    *existed = true;

    std::vector<Frame*> freed;
    for (size_t j = path.size() - 1; j >= 1; --j) {
      if (!underfull(path[j].node)) break;
      rebalance(op, path[j - 1].node, path[j], &freed);
    }
    Frame* retired_root = nullptr;
    if (anchor != nullptr) {
      Frame* r = path[0].node;
      if (hdr(r->data)->kind == kInner && count_of(r->data) == 0) {
        anchor_of(anchor->data)->root = hdr(r->data)->link;
        anchor_of(anchor->data)->root_level = static_cast<uint16_t>(hdr(r->data)->level - 1);
        op.touch(anchor);
        freed.push_back(r);
        retired_root = root_frame_;
        root_frame_ = pool_.pin(hdr(r->data)->link);  // its only child becomes the root
      }
    }
    for (Frame* f : freed) release_page(op, f);
    Lsn end = op.commit(wal_, tag);
    if (retired_root != nullptr) pool_.unpin(retired_root, false);
    return end;
  }
}

// Fixes an underfull node by merging it with its sibling when both fit in one page, otherwise
// by moving entries over from the sibling. A merge always keeps the left page.
void BPlusTree::rebalance(Op& op, Frame* parent, const Step& st, std::vector<Frame*>* freed) {
  Frame* left = st.sibling_is_right ? st.node : st.sibling;
  Frame* right = st.sibling_is_right ? st.sibling : st.node;
  const uint16_t sep_pos = st.sibling_is_right ? st.slot : static_cast<uint16_t>(st.slot - 1);
  unsigned char* l = left->data;
  unsigned char* r = right->data;
  unsigned char* q = parent->data;

  if (hdr(l)->kind == kLeaf) {
    size_t ln = count_of(l), rn = count_of(r), n = ln + rn;
    if (n <= leaf_max_) {
      std::memcpy(slots(l) + ln, slots(r), rn * sizeof(Entry));
      hdr(l)->count = static_cast<uint16_t>(n);
      hdr(l)->link = hdr(r)->link;
      remove_at(q, sep_pos);
      freed->push_back(right);
    } else {
      Entry all[2 * kMaxEntries];
      std::memcpy(all, slots(l), ln * sizeof(Entry));
      std::memcpy(all + ln, slots(r), rn * sizeof(Entry));
      size_t keep = n / 2;
      set_leaf_entries(l, all, keep);
      set_leaf_entries(r, all + keep, n - keep);
      slots(q)[sep_pos].key = all[keep].key;
    }
  } else {
    uint64_t keys[2 * kMaxEntries + 1];
    PageId kids[2 * kMaxEntries + 2];
    size_t ln = unpack_inner(l, keys, kids);
    keys[ln] = slots(q)[sep_pos].key;  // the separator comes down between the two halves
    size_t rn = unpack_inner(r, keys + ln + 1, kids + ln + 1);
    size_t total = ln + 1 + rn;
    if (total <= inner_max_) {
      pack_inner(l, keys, kids, total);
      remove_at(q, sep_pos);
      freed->push_back(right);
    } else {
      size_t left_keys = (total - 1) / 2;  // keys[left_keys] goes up as the new separator
      pack_inner(l, keys, kids, left_keys);
      pack_inner(r, keys + left_keys + 1, kids + left_keys + 1, total - left_keys - 1);
      slots(q)[sep_pos].key = keys[left_keys];
    }
  }
  op.touch(left);
  op.touch(right);
  op.touch(parent);
}

// Takes n pages from the free list, then from past the end of the file. They count as changed;
// the caller must fill in all of them.
std::vector<Frame*> BPlusTree::allocate(Op& op, size_t n) {
  Frame* m = op.meta();
  MetaBody* mb = meta_of(m->data);
  PageId free_head = mb->free_head;
  uint32_t page_count = mb->page_count;
  std::vector<Frame*> out;
  while (out.size() < n) {
    if (free_head != kNoPage) {
      // Free pages are reachable from nowhere but the free list, so this latch never waits.
      Frame* f = op.latch(free_head, true);
      if (kind_of(f->data) != PageKind::kFree) throw DbError("free list points at a page in use");
      free_head = hdr(f->data)->link;
      out.push_back(f);
    } else {
      if (page_count == UINT32_MAX) throw DbError("data file is full");
      out.push_back(op.latch_new(page_count++));
    }
  }
  mb->free_head = free_head;
  mb->page_count = page_count;
  op.touch(m);
  for (Frame* f : out) op.touch(f);
  return out;
}

void BPlusTree::release_page(Op& op, Frame* f) {
  Frame* m = op.meta();
  MetaBody* mb = meta_of(m->data);
  init_page(f->data, f->page_id, static_cast<uint16_t>(PageKind::kFree), 0);
  hdr(f->data)->link = mb->free_head;
  mb->free_head = f->page_id;
  op.touch(f);
  op.touch(m);
}

TreeCounters BPlusTree::counters() const {
  TreeCounters c;
  c.pessimistic_writes = pessimistic_writes_.load(std::memory_order_relaxed);
  c.sibling_retries = sibling_retries_.load(std::memory_order_relaxed);
  return c;
}

namespace {

[[noreturn]] void broken(const std::string& what, PageId id) {
  throw DbError("tree check: " + what + " (page " + std::to_string(id) + ")");
}

std::vector<unsigned char> copy_page(BufferPool& pool, PageId id) {
  Frame* f = pool.pin(id);
  f->latch.lock_shared();
  std::vector<unsigned char> page(f->data, f->data + kPageSize);
  f->latch.unlock_shared();
  pool.unpin(f, false);
  return page;
}

}  // namespace

TreeShape BPlusTree::check() {
  std::vector<unsigned char> meta = copy_page(pool_, kMetaPageId);
  const MetaBody mb = *meta_of(meta.data());
  if (kind_of(meta.data()) != PageKind::kMeta || mb.magic != kMetaMagic) broken("bad meta page", 0);
  std::vector<unsigned char> anchor = copy_page(pool_, kAnchorPageId);
  const AnchorBody ab = *anchor_of(anchor.data());

  if (root_frame_->page_id != ab.root) broken("cached root frame is not the anchor's root", ab.root);
  TreeShape shape;
  shape.page_count = mb.page_count;
  shape.height = static_cast<size_t>(ab.root_level) + 1;
  std::vector<bool> seen(mb.page_count, false);
  seen[kMetaPageId] = seen[kAnchorPageId] = true;
  std::vector<PageId> leaves;
  check_node(ab.root, ab.root_level, true, false, 0, false, 0, &seen, &leaves, &shape);

  // Following the right links from the leftmost leaf must visit the leaves in key order.
  PageId at = leaves.front();
  for (PageId expected : leaves) {
    if (at != expected) broken("leaf chain skips or reorders leaves", expected);
    at = hdr(copy_page(pool_, at).data())->link;
  }
  if (at != kNoPage) broken("last leaf links onward", leaves.back());

  for (PageId f = mb.free_head; f != kNoPage;) {
    if (f >= mb.page_count || seen[f]) broken("free list reaches a used or repeated page", f);
    seen[f] = true;
    std::vector<unsigned char> page = copy_page(pool_, f);
    if (kind_of(page.data()) != PageKind::kFree) broken("free list page is not marked free", f);
    ++shape.free_pages;
    f = hdr(page.data())->link;
  }
  for (PageId id = 0; id < mb.page_count; ++id) {
    if (!seen[id]) broken("page is neither in the tree nor on the free list", id);
  }
  return shape;
}

void BPlusTree::check_node(PageId id, uint16_t level, bool is_root, bool has_lo, uint64_t lo,
                           bool has_hi, uint64_t hi, std::vector<bool>* seen,
                           std::vector<PageId>* leaves, TreeShape* shape) {
  if (id >= seen->size() || (*seen)[id]) broken("child pointer out of range or shared", id);
  (*seen)[id] = true;
  std::vector<unsigned char> page = copy_page(pool_, id);
  const unsigned char* p = page.data();
  const PageHeader* h = hdr(p);
  if (h->self != id) broken("page id in header does not match", id);
  if (h->level != level) broken("leaves are not all at the same depth", id);
  const bool leaf = level == 0;
  if (h->kind != (leaf ? kLeaf : kInner)) broken("wrong page kind for its level", id);
  const size_t max = leaf ? leaf_max_ : inner_max_;
  const size_t min = leaf ? leaf_min_ : inner_min_;
  if (h->count > max) broken("node holds more than the maximum", id);
  if (!is_root && h->count < min) broken("node is below the minimum fill", id);
  if (is_root && !leaf && h->count < 1) broken("inner root has no separator", id);
  const Entry* e = slots(p);
  for (size_t i = 0; i < h->count; ++i) {
    if (i > 0 && e[i - 1].key >= e[i].key) broken("keys out of order", id);
    if (has_lo && e[i].key < lo) broken("key below the separator on the left", id);
    if (has_hi && e[i].key >= hi) broken("key at or above the separator on the right", id);
  }
  if (leaf) {
    leaves->push_back(id);
    shape->entries += h->count;
    ++shape->leaves;
    return;
  }
  ++shape->inner_nodes;
  for (uint16_t s = 0; s <= h->count; ++s) {
    bool child_has_lo = s == 0 ? has_lo : true;
    uint64_t child_lo = s == 0 ? lo : e[s - 1].key;
    bool child_has_hi = s == h->count ? has_hi : true;
    uint64_t child_hi = s == h->count ? hi : e[s].key;
    check_node(child(p, s), static_cast<uint16_t>(level - 1), false, child_has_lo, child_lo,
               child_has_hi, child_hi, seen, leaves, shape);
  }
}

}  // namespace kvdb
