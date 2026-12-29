// Public interface: a durable, thread-safe map from uint64 keys to uint64 values.
//
// Files: "<path>.db" holds the pages, "<path>.wal" the write-ahead log.
//
// Durability: put, erase and write return after their log record is durable (unless
// Options::sync_commit is false). A WriteBatch is atomic: after a crash either all of its
// operations are present or none are. Readers can see a batch half applied while it runs;
// there is no isolation beyond single operations. A read can return a value whose writer is still
// waiting for its fsync.
//
// Errors: DbError from put or erase means the operation is not in the tree, unless the error came
// from the log or a checkpoint; then its outcome is unknown until the database is opened again.
// After such an error, or one that stops a batch part way, every later write and checkpoint
// throws. Opening the database again recovers everything that was acknowledged.
#pragma once

#include <functional>
#include <memory>
#include <shared_mutex>
#include <string>
#include <vector>

#include "bplus_tree.hpp"

namespace kvdb {

struct Options {
  size_t pool_frames = 4096;  // 16 MiB of pages
  size_t pool_shards = 8;
  // Fan-out used when the database is created; an existing database keeps its own.
  uint16_t leaf_max = static_cast<uint16_t>(kMaxEntries);
  uint16_t inner_max = static_cast<uint16_t>(kMaxEntries);
  // Wait for fsync of the log before put/erase/write return. With false, a crash can lose
  // recent operations (but never half of an operation or half of a batch).
  bool sync_commit = true;
  // When the log grows past this, the next write runs a checkpoint and starts a new log.
  uint64_t checkpoint_bytes = uint64_t{64} << 20;
  int pin_wait_ms = 5000;
  // Test hook. Called with "batch-durable" once a batch's commit record is durable (before its
  // steps run) and with "batch-step" after each step of a batch has been applied.
  std::function<void(const char*)> on_event;
};

class WriteBatch {
 public:
  enum class Kind : uint8_t { kPut = 1, kErase = 2 };
  struct Item {
    Kind kind;
    uint64_t key;
    uint64_t value;
  };
  void put(uint64_t key, uint64_t value) { items_.push_back(Item{Kind::kPut, key, value}); }
  void erase(uint64_t key) { items_.push_back(Item{Kind::kErase, key, 0}); }
  void clear() { items_.clear(); }
  bool empty() const { return items_.empty(); }
  size_t size() const { return items_.size(); }
  const std::vector<Item>& items() const { return items_; }

 private:
  std::vector<Item> items_;
};

struct DbStats {
  PoolStats pool;
  TreeCounters tree;
  uint64_t checkpoints = 0;
  uint64_t log_syncs = 0;
  uint64_t log_bytes = 0;  // since the last checkpoint
  size_t redo_records = 0;          // replayed at the last open
  size_t batch_steps_finished = 0;  // batch steps re-run at the last open
  size_t pages_repaired = 0;        // torn or damaged pages rewritten from the log at the last open
};

class Db {
 public:
  // Opens or creates the database and runs crash recovery.
  static std::unique_ptr<Db> open(Env& env, const std::string& path, const Options& options);
  // Runs a final checkpoint if open succeeded and no error stopped the engine. Errors are
  // reported on stderr, not thrown.
  ~Db();

  Db(const Db&) = delete;
  Db& operator=(const Db&) = delete;

  bool get(uint64_t key, uint64_t* value);
  void put(uint64_t key, uint64_t value);
  bool erase(uint64_t key);  // true if the key was present
  std::vector<KeyValue> scan(uint64_t lo, uint64_t hi, size_t limit = SIZE_MAX);
  void write(const WriteBatch& batch);

  // Writes all dirty pages and starts a new, empty log.
  void checkpoint();

  TreeShape check() { return tree_->check(); }
  DbStats stats() const;

 private:
  Db(Env& env, std::string path, Options options);
  void recover();
  void apply(const WriteBatch::Item& item, OpTag tag);
  void checkpoint_locked();
  void require_running() const;
  void maybe_checkpoint();

  Env& env_;
  std::string path_;
  Options opt_;
  std::unique_ptr<File> data_;
  std::unique_ptr<Wal> wal_;
  std::unique_ptr<BufferPool> pool_;
  std::unique_ptr<BPlusTree> tree_;
  // Writers hold it shared for a whole operation or batch; a checkpoint holds it exclusively.
  std::shared_mutex checkpoint_mu_;
  // A batch or a checkpoint failed part way. The log must be kept for recovery, so no checkpoint
  // may run. Set while checkpoint_mu_ is held.
  std::atomic<bool> stopped_{false};
  std::atomic<uint64_t> checkpoints_{0};
  size_t redo_records_ = 0;
  size_t batch_steps_finished_ = 0;
  size_t pages_repaired_ = 0;
  bool opened_ = false;  // recovery finished; only then does the destructor checkpoint
};

}  // namespace kvdb
