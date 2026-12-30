#include "db.hpp"

#include <cstdio>
#include <cstring>
#include <map>
#include <set>

namespace kvdb {

namespace {

// Batch commit record body: item count (4), then {kind (1), padding (7), key (8), value (8)}.
constexpr size_t kBatchItemSize = 24;

struct PendingBatch {
  std::vector<WriteBatch::Item> items;
  std::vector<bool> done;
};

WriteBatch::Item read_item(const unsigned char* p) {
  WriteBatch::Item it;
  it.kind = static_cast<WriteBatch::Kind>(p[0]);
  std::memcpy(&it.key, p + 8, 8);
  std::memcpy(&it.value, p + 16, 8);
  return it;
}

}  // namespace

Db::Db(Env& env, std::string path, Options options)
    : env_(env), path_(std::move(path)), opt_(std::move(options)) {}

std::unique_ptr<Db> Db::open(Env& env, const std::string& path, const Options& options) {
  if (options.leaf_max < 4 || options.leaf_max > kMaxEntries || options.inner_max < 4 ||
      options.inner_max > kMaxEntries) {
    throw DbError("leaf_max and inner_max must be between 4 and " + std::to_string(kMaxEntries));
  }
  std::unique_ptr<Db> db(new Db(env, path, options));
  db->recover();
  return db;
}

// Recovery replays every intact page-image record in log order (repeating history), then
// finishes batches whose commit record survived but whose steps did not all reach the log,
// then checkpoints so the next run starts from an empty log.
void Db::recover() {
  const std::string db_path = path_ + ".db";
  const std::string wal_path = path_ + ".wal";
  const bool had_data = env_.exists(db_path);
  data_ = env_.open(db_path);
  if (data_->size() > 0 && !env_.exists(wal_path)) {
    throw DbError("data file exists but its log is missing: " + wal_path);
  }
  wal_ = std::make_unique<Wal>(env_, wal_path);
  if (data_->size() == 0 && wal_->was_reset()) {
    if (!had_data) env_.remove(db_path);  // the empty file that open() just made
    throw DbError("log exists but its data file is missing or empty: " + db_path);
  }
  pool_ = std::make_unique<BufferPool>(*data_, opt_.pool_frames, opt_.pool_shards, opt_.pin_wait_ms);
  pool_->attach_wal(wal_.get());
  tree_ = std::make_unique<BPlusTree>(*pool_, *wal_);

  std::vector<LogRecord> records = wal_->read_intact_records();
  std::map<Lsn, PendingBatch> batches;
  std::set<PageId> rewritten;
  pool_->set_recovery_mode(true);
  for (const LogRecord& rec : records) {
    const unsigned char* b = rec.body.data();
    const size_t blen = rec.body.size();
    if (rec.type == RecordType::kBatch) {
      uint32_t n;
      if (blen < 4) throw DbError("short batch record");
      std::memcpy(&n, b, 4);
      if (blen != 4 + size_t{n} * kBatchItemSize) throw DbError("batch record has the wrong size");
      PendingBatch pb;
      for (uint32_t i = 0; i < n; ++i) pb.items.push_back(read_item(b + 4 + i * kBatchItemSize));
      pb.done.assign(n, false);
      batches.emplace(rec.end, std::move(pb));
      continue;
    }
    Lsn batch;
    uint32_t index, images;
    if (blen < 16) throw DbError("short page-image record");
    std::memcpy(&batch, b, 8);
    std::memcpy(&index, b + 8, 4);
    std::memcpy(&images, b + 12, 4);
    size_t off = 16;
    for (uint32_t i = 0; i < images; ++i) {
      uint32_t id, len;
      if (off + 8 > blen) throw DbError("page-image record is cut short");
      std::memcpy(&id, b + off, 4);
      std::memcpy(&len, b + off + 4, 4);
      if (len < sizeof(PageHeader) || len > kPageSize || off + 8 + len > blen) {
        throw DbError("page image has a bad length");
      }
      Frame* f = pool_->pin(id);
      bool newer = hdr(f->data)->lsn < rec.end;
      if (newer) {
        std::memcpy(f->data, b + off + 8, len);
        std::memset(f->data + len, 0, kPageSize - len);
        hdr(f->data)->lsn = rec.end;
      }
      pool_->unpin(f, newer);
      rewritten.insert(id);
      off += 8 + len;
    }
    if (batch != 0) {
      auto it = batches.find(batch);
      if (it == batches.end() || index >= it->second.done.size()) {
        throw DbError("batch step without its commit record");
      }
      it->second.done[index] = true;
    }
  }
  pool_->set_recovery_mode(false);
  redo_records_ = records.size();
  for (PageId id : pool_->damaged_pages()) {
    if (rewritten.count(id) == 0) {
      throw DbError("page " + std::to_string(id) + " is damaged and the log has no image of it");
    }
    ++pages_repaired_;
  }

  Frame* m = pool_->pin(kMetaPageId);
  const bool blank = kind_of(m->data) == PageKind::kBlank;
  pool_->unpin(m, false);
  if (blank) {
    if (!records.empty() || data_->size() > 0) throw DbError("meta page missing from a used database");
    tree_->format(opt_.leaf_max, opt_.inner_max);
  } else {
    tree_->load_settings();
  }

  for (auto& kv : batches) {
    for (uint32_t i = 0; i < kv.second.items.size(); ++i) {
      if (kv.second.done[i]) continue;
      apply(kv.second.items[i], OpTag{kv.first, i});
      ++batch_steps_finished_;
    }
  }
  checkpoint_locked();
  opened_ = true;
}

Db::~Db() {
  if (!opened_ || stopped_ || wal_->failed()) return;  // the next open recovers from the log
  try {
    std::unique_lock<std::shared_mutex> lk(checkpoint_mu_);
    checkpoint_locked();
  } catch (const std::exception& e) {
    std::fprintf(stderr, "kvdb: final checkpoint failed: %s\n", e.what());
  }
}

bool Db::get(uint64_t key, uint64_t* value) { return tree_->get(key, value); }

std::vector<KeyValue> Db::scan(uint64_t lo, uint64_t hi, size_t limit) {
  std::vector<KeyValue> out;
  tree_->scan(lo, hi, limit, &out);
  return out;
}

void Db::put(uint64_t key, uint64_t value) {
  {
    std::shared_lock<std::shared_mutex> lk(checkpoint_mu_);
    require_running();
    Lsn end = tree_->put(key, value, OpTag{});
    if (opt_.sync_commit) wal_->sync_until(end);
  }
  maybe_checkpoint();
}

bool Db::erase(uint64_t key) {
  bool existed;
  {
    std::shared_lock<std::shared_mutex> lk(checkpoint_mu_);
    require_running();
    Lsn end = tree_->erase(key, OpTag{}, &existed);
    if (opt_.sync_commit) wal_->sync_until(end);
  }
  maybe_checkpoint();
  return existed;
}

// The commit record goes to the log first; once it is durable the batch counts as committed
// and its steps are applied one by one. If the process dies part way, recovery runs the steps
// that have no record yet.
void Db::write(const WriteBatch& batch) {
  if (batch.empty()) return;
  const auto& items = batch.items();
  if (items.size() > UINT32_MAX) throw DbError("batch too large");
  {
    std::shared_lock<std::shared_mutex> lk(checkpoint_mu_);
    require_running();
    const size_t body = 4 + items.size() * kBatchItemSize;
    Lsn id = wal_->append(RecordType::kBatch, body, [&](unsigned char* out) {
      uint32_t n = static_cast<uint32_t>(items.size());
      std::memcpy(out, &n, 4);
      for (size_t i = 0; i < items.size(); ++i) {
        unsigned char* w = out + 4 + i * kBatchItemSize;
        std::memset(w, 0, kBatchItemSize);
        w[0] = static_cast<unsigned char>(items[i].kind);
        std::memcpy(w + 8, &items[i].key, 8);
        std::memcpy(w + 16, &items[i].value, 8);
      }
    });
    if (opt_.sync_commit) wal_->sync_until(id);
    if (opt_.on_event) opt_.on_event("batch-durable");
    try {
      for (size_t i = 0; i < items.size(); ++i) {
        apply(items[i], OpTag{id, static_cast<uint32_t>(i)});
        if (opt_.on_event) opt_.on_event("batch-step");
      }
    } catch (...) {
      stopped_ = true;  // committed but not finished: only recovery can run the missing steps
      throw;
    }
  }
  maybe_checkpoint();
}

void Db::apply(const WriteBatch::Item& item, OpTag tag) {
  if (item.kind == WriteBatch::Kind::kPut) {
    tree_->put(item.key, item.value, tag);
  } else if (item.kind == WriteBatch::Kind::kErase) {
    bool existed;
    tree_->erase(item.key, tag, &existed);
  } else {
    throw DbError("unknown batch item kind");
  }
}

void Db::checkpoint() {
  std::unique_lock<std::shared_mutex> lk(checkpoint_mu_);
  checkpoint_locked();
}

// The log must be durable before any page it covers is written (write-ahead rule), and the
// pages must be durable before the log that could repair them is dropped.
void Db::checkpoint_locked() {
  require_running();
  try {
    wal_->sync_until(wal_->end_lsn());
    pool_->flush_all();
    wal_->reset();
  } catch (...) {
    stopped_ = true;  // a retried fsync could succeed without the pages the failed one lost
    throw;
  }
  checkpoints_.fetch_add(1, std::memory_order_relaxed);
}

void Db::require_running() const {
  if (stopped_ || wal_->failed()) {
    throw DbError("stopped by an earlier error, open the database again to recover: " + path_);
  }
}

void Db::maybe_checkpoint() {
  if (wal_->bytes_since_reset() < opt_.checkpoint_bytes) return;
  std::unique_lock<std::shared_mutex> lk(checkpoint_mu_);
  if (wal_->bytes_since_reset() >= opt_.checkpoint_bytes) checkpoint_locked();
}

DbStats Db::stats() const {
  DbStats s;
  s.pool = pool_->stats();
  s.tree = tree_->counters();
  s.checkpoints = checkpoints_.load(std::memory_order_relaxed);
  s.log_syncs = wal_->sync_count();
  s.log_bytes = wal_->bytes_since_reset();
  s.redo_records = redo_records_;
  s.batch_steps_finished = batch_steps_finished_;
  s.pages_repaired = pages_repaired_;
  return s;
}

}  // namespace kvdb
