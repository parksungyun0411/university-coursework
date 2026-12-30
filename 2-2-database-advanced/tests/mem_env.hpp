// In-memory file system for crash tests.
//
// Each file keeps the bytes that are durable (made so by sync) and the writes issued since. The
// directory works the same way: a created, renamed or removed name is durable only after a
// directory sync (sync_dir, or the one that ends a rename).
//
// crash_at(n, filter) picks the n-th mutating call (write, sync, rename or directory sync) whose
// description contains filter as the moment the power goes out. The engine keeps running after
// that point and sees its own writes, but nothing it does afterwards reaches the "disk".
//
// crash_now() cuts the power between two file operations instead.
//
// fail_at(n, filter) makes the n-th matching call throw once, the way a disk error reaches the
// engine: a write gets half way, a sync drops the writes it was meant to save (later syncs do
// not bring them back), a rename takes effect but its directory sync reports an error.
//
// power_loss_image() then builds what a restart would find: the durable bytes, each later write
// either kept or lost at random, and the write that was in progress at the crash cut off at a
// random length (a torn write). Names that were not durable yet are kept or lost the same way.
//
// process_kill_image() builds what a restart finds when only the process died at that point: every
// write it had issued is still there to read, but the unsynced ones can yet be lost to a power cut.
#pragma once

#include <algorithm>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <vector>

#include "env.hpp"

class MemEnv : public kvdb::Env {
 public:
  MemEnv() = default;

  std::unique_ptr<kvdb::File> open(const std::string& path) override {
    std::lock_guard<std::mutex> lk(mu_);
    auto& node = live_[path];
    if (!node) {
      node = std::make_shared<Node>();
      change_names(NameChange{"", path, node});
    }
    return std::make_unique<MemFile>(this, node, path);
  }

  bool exists(const std::string& path) override {
    std::lock_guard<std::mutex> lk(mu_);
    return live_.count(path) != 0;
  }

  void rename(const std::string& from, const std::string& to) override {
    std::lock_guard<std::mutex> lk(mu_);
    tick("rename " + to);
    auto it = live_.find(from);
    if (it == live_.end()) throw kvdb::DbError("rename: no such file " + from);
    auto node = it->second;
    live_.erase(it);
    live_[to] = node;
    change_names(NameChange{from, to, node});
    if (take_fault()) throw kvdb::DbError("injected rename error: " + to);
    sync_names();
  }

  void remove(const std::string& path) override {
    std::lock_guard<std::mutex> lk(mu_);
    if (live_.erase(path) != 0) change_names(NameChange{path, "", nullptr});
  }

  void sync_dir(const std::string&) override {
    std::lock_guard<std::mutex> lk(mu_);
    sync_names();
  }

  // The n-th (1-based) mutating call whose description contains filter becomes the crash.
  void crash_at(uint64_t n, const std::string& filter = "") {
    std::lock_guard<std::mutex> lk(mu_);
    countdown_ = n;
    filter_ = filter;
  }

  // The n-th (1-based) mutating call whose description contains filter fails with a DbError.
  void fail_at(uint64_t n, const std::string& filter) {
    std::lock_guard<std::mutex> lk(mu_);
    fault_countdown_ = n;
    fault_filter_ = filter;
  }

  // Cuts the power between two file operations.
  void crash_now(const std::string& why) {
    std::lock_guard<std::mutex> lk(mu_);
    if (crashed_) return;
    crashed_ = true;
    crash_point_ = why;
    at_crash_ = live_;
  }

  bool crashed() const {
    std::lock_guard<std::mutex> lk(mu_);
    return crashed_;
  }

  std::string crash_point() const {
    std::lock_guard<std::mutex> lk(mu_);
    return crash_point_;
  }

  uint64_t mutating_calls() const {
    std::lock_guard<std::mutex> lk(mu_);
    return calls_;
  }

  uint64_t matching_calls(const std::string& filter) const {
    std::lock_guard<std::mutex> lk(mu_);
    uint64_t n = 0;
    for (const auto& d : history_) n += d.find(filter) != std::string::npos;
    return n;
  }

  // What a restart finds after the crash (or, without a crash, after a power cut right now).
  std::unique_ptr<MemEnv> power_loss_image(uint64_t seed) const {
    std::lock_guard<std::mutex> lk(mu_);
    std::mt19937_64 rng(seed);
    auto out = std::make_unique<MemEnv>();
    std::mt19937_64 name_rng(~seed);
    Names names = durable_names_;
    for (const NameChange& c : pending_names_) {
      if (name_rng() % 2 == 0) c.apply(names);
    }
    for (const auto& kv : names) {
      const Node& n = *kv.second;
      auto copy = std::make_shared<Node>();
      std::vector<unsigned char> bytes = n.durable;
      for (const Write& w : n.pending) {
        size_t len = w.bytes.size();
        if (w.torn) {
          // Half the time the cut falls in the first 256 bytes, where a small page keeps all
          // of its data; otherwise anywhere in the write.
          size_t span = rng() % 2 == 0 ? std::min<size_t>(w.bytes.size(), 256) : w.bytes.size();
          len = static_cast<size_t>(rng() % (span + 1));
        } else if (rng() % 2 == 0) {
          continue;
        }
        if (bytes.size() < w.off + len) bytes.resize(w.off + len, 0);
        std::copy(w.bytes.begin(), w.bytes.begin() + static_cast<std::ptrdiff_t>(len),
                  bytes.begin() + static_cast<std::ptrdiff_t>(w.off));
      }
      copy->live = bytes;
      copy->durable = bytes;
      out->live_[kv.first] = copy;
    }
    out->durable_names_ = out->live_;
    return out;
  }

  // What a restart finds when the process was killed at the crash and the machine kept running.
  std::unique_ptr<MemEnv> process_kill_image(uint64_t seed) const {
    std::lock_guard<std::mutex> lk(mu_);
    std::mt19937_64 rng(seed);
    auto out = std::make_unique<MemEnv>();
    std::map<const Node*, std::shared_ptr<Node>> copies;  // a file can have a durable and a newer name
    auto copy_of = [&](const std::shared_ptr<Node>& node) {
      if (!node) return node;
      auto& copy = copies[node.get()];
      if (copy) return copy;
      copy = std::make_shared<Node>();
      copy->live = copy->durable = node->durable;
      copy->pending = node->pending;
      for (Write& w : copy->pending) {
        if (w.torn) w.bytes.resize(static_cast<size_t>(rng() % (w.bytes.size() + 1)));
        w.torn = false;
        if (copy->live.size() < w.off + w.bytes.size()) copy->live.resize(w.off + w.bytes.size(), 0);
        std::copy(w.bytes.begin(), w.bytes.end(), copy->live.begin() + static_cast<std::ptrdiff_t>(w.off));
      }
      return copy;
    };
    for (const auto& kv : crashed_ ? at_crash_ : live_) out->live_[kv.first] = copy_of(kv.second);
    for (const auto& kv : durable_names_) out->durable_names_[kv.first] = copy_of(kv.second);
    for (const NameChange& c : pending_names_) {
      out->pending_names_.push_back(NameChange{c.from, c.to, copy_of(c.node)});
    }
    return out;
  }

  // Bytes of a file as the engine currently sees them.
  std::vector<unsigned char> contents(const std::string& path) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = live_.find(path);
    return it == live_.end() ? std::vector<unsigned char>{} : it->second->live;
  }

  // Overwrites bytes of a file as if the disk had been changed behind the engine's back.
  void poke(const std::string& path, uint64_t off, const std::vector<unsigned char>& bytes) {
    std::lock_guard<std::mutex> lk(mu_);
    Node& n = *live_.at(path);
    for (auto* v : {&n.live, &n.durable}) {
      if (v->size() < off + bytes.size()) v->resize(off + bytes.size(), 0);
      std::copy(bytes.begin(), bytes.end(), v->begin() + static_cast<std::ptrdiff_t>(off));
    }
  }

 private:
  struct Write {
    uint64_t off;
    std::vector<unsigned char> bytes;
    bool torn;
  };
  struct Node {
    std::vector<unsigned char> live;     // what reads return
    std::vector<unsigned char> durable;  // what survives a power cut for sure
    std::vector<Write> pending;          // writes since the last sync, in order
  };
  using Names = std::map<std::string, std::shared_ptr<Node>>;
  struct NameChange {  // a new file has no `from`, a removed one has no `to`
    std::string from, to;
    std::shared_ptr<Node> node;
    void apply(Names& names) const {
      if (!from.empty()) names.erase(from);
      if (!to.empty()) names[to] = node;
    }
  };

  class MemFile : public kvdb::File {
   public:
    MemFile(MemEnv* env, std::shared_ptr<Node> node, std::string name)
        : env_(env), node_(std::move(node)), name_(std::move(name)) {}

    size_t read_at(uint64_t off, void* buf, size_t n) override {
      std::lock_guard<std::mutex> lk(env_->mu_);
      const auto& v = node_->live;
      if (off >= v.size()) return 0;
      size_t len = std::min<size_t>(n, v.size() - off);
      std::copy(v.begin() + static_cast<std::ptrdiff_t>(off),
                v.begin() + static_cast<std::ptrdiff_t>(off + len), static_cast<unsigned char*>(buf));
      return len;
    }

    void write_at(uint64_t off, const void* buf, size_t n) override {
      std::lock_guard<std::mutex> lk(env_->mu_);
      const bool before = env_->crashed_;
      const bool is_crash = env_->tick("write " + name_);
      const bool fault = env_->take_fault();
      if (fault) n /= 2;
      const auto* p = static_cast<const unsigned char*>(buf);
      if (!before) node_->pending.push_back(Write{off, std::vector<unsigned char>(p, p + n), is_crash});
      auto& v = node_->live;
      if (v.size() < off + n) v.resize(off + n, 0);
      std::copy(p, p + n, v.begin() + static_cast<std::ptrdiff_t>(off));
      if (fault) throw kvdb::DbError("injected write error: " + name_);
    }

    void sync() override {
      std::lock_guard<std::mutex> lk(env_->mu_);
      const bool before = env_->crashed_;
      const bool is_crash = env_->tick("sync " + name_);
      if (env_->take_fault()) {
        node_->pending.clear();
        throw kvdb::DbError("injected sync error: " + name_);
      }
      if (before || is_crash) return;  // a sync cut off by the crash makes nothing durable
      auto& d = node_->durable;
      for (const Write& w : node_->pending) {
        if (d.size() < w.off + w.bytes.size()) d.resize(w.off + w.bytes.size(), 0);
        std::copy(w.bytes.begin(), w.bytes.end(), d.begin() + static_cast<std::ptrdiff_t>(w.off));
      }
      node_->pending.clear();
    }

    uint64_t size() override {
      std::lock_guard<std::mutex> lk(env_->mu_);
      return node_->live.size();
    }

   private:
    MemEnv* env_;
    std::shared_ptr<Node> node_;
    std::string name_;
  };

  // Counts a mutating call; returns true if it is the crash. Caller holds mu_.
  bool tick(const std::string& what) {
    if (crashed_) return false;
    ++calls_;
    history_.push_back(what);
    if (fault_countdown_ != 0 && what.find(fault_filter_) != std::string::npos) {
      fault_due_ = --fault_countdown_ == 0;
    }
    if (countdown_ == 0 || what.find(filter_) == std::string::npos) return false;
    if (--countdown_ != 0) return false;
    crashed_ = true;
    crash_point_ = what;
    at_crash_ = live_;
    return true;
  }

  // Caller holds mu_.
  void change_names(NameChange c) {
    if (!crashed_) pending_names_.push_back(std::move(c));
  }

  // The directory sync. Caller holds mu_.
  void sync_names() {
    if (crashed_ || tick("directory sync")) return;
    pending_names_.clear();
    durable_names_ = live_;
  }

  // True once, for the call that fail_at picked. Caller holds mu_.
  bool take_fault() {
    const bool due = fault_due_;
    fault_due_ = false;
    return due;
  }

  mutable std::mutex mu_;
  Names live_;
  Names at_crash_;       // directory as it was at the crash
  Names durable_names_;  // names that survive a power cut for sure
  std::vector<NameChange> pending_names_;  // changes since the last directory sync, in order
  uint64_t countdown_ = 0;
  std::string filter_;
  uint64_t fault_countdown_ = 0;
  std::string fault_filter_;
  bool fault_due_ = false;
  bool crashed_ = false;
  std::string crash_point_;
  uint64_t calls_ = 0;
  std::vector<std::string> history_;
};
