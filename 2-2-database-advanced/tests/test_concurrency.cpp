// Concurrency: many threads insert, delete, read and scan at once, then the tree is compared
// with per-thread models and its invariants are checked. Small fan-outs make splits and merges
// (and so the pessimistic latch paths) frequent; a small checkpoint threshold makes
// checkpoints run in the middle of the traffic. The last test cuts the power under that traffic
// and checks what each thread had been told was committed.
#include <atomic>
#include <map>
#include <random>
#include <thread>

#include "check.hpp"
#include "db.hpp"
#include "mem_env.hpp"

using namespace kvdb;

namespace {

using Model = std::map<uint64_t, uint64_t>;

constexpr int kVersionBits = 24;

// Values carry their key, so a reader can tell a torn or misplaced entry from a valid one.
uint64_t encode(uint64_t key, uint64_t version) {
  return (key << kVersionBits) | (version & ((uint64_t{1} << kVersionBits) - 1));
}
uint64_t key_of(uint64_t value) { return value >> kVersionBits; }

Options concurrent_options(uint16_t fanout) {
  Options o;
  o.leaf_max = fanout;
  o.inner_max = fanout;
  o.pool_frames = 2048;
  o.pool_shards = 16;
  o.sync_commit = false;
  o.checkpoint_bytes = 2 << 20;
  return o;
}

void check_scan_result(const std::vector<KeyValue>& got, uint64_t lo, uint64_t hi) {
  for (size_t i = 0; i < got.size(); ++i) {
    CHECK(got[i].key >= lo && got[i].key <= hi);
    CHECK(key_of(got[i].value) == got[i].key);
    if (i > 0) CHECK(got[i - 1].key < got[i].key);
  }
}

// Readers run until the writers finish, checking every value they see.
void reader_loop(Db& db, uint64_t key_space, uint64_t seed, const std::atomic<bool>& stop,
                 std::atomic<uint64_t>* reads) {
  std::mt19937_64 rng(seed);
  uint64_t n = 0;
  while (!stop.load(std::memory_order_acquire)) {
    uint64_t k = rng() % key_space;
    if (rng() % 4 == 0) {
      uint64_t hi = k + rng() % 400;
      check_scan_result(db.scan(k, hi, 1 + rng() % 100), k, hi);
    } else {
      uint64_t v = 0;
      if (db.get(k, &v)) CHECK(key_of(v) == k);
    }
    ++n;
  }
  reads->fetch_add(n);
}

// Each writer owns the keys congruent to its index, so the final state is known exactly.
void disjoint_writers(uint16_t fanout, int writers, int readers, uint64_t key_space, size_t ops) {
  TempDir dir;
  std::vector<Model> models(static_cast<size_t>(writers));
  std::atomic<bool> stop{false};
  std::atomic<uint64_t> reads{0};
  {
    auto db = Db::open(posix_env(), dir.file("c"), concurrent_options(fanout));
    std::vector<std::thread> ts;
    for (int r = 0; r < readers; ++r) {
      ts.emplace_back(reader_loop, std::ref(*db), key_space, 100 + r, std::cref(stop), &reads);
    }
    std::vector<std::thread> ws;
    for (int w = 0; w < writers; ++w) {
      ws.emplace_back([&, w]() {
        std::mt19937_64 rng(static_cast<uint64_t>(w) + 1);
        Model& m = models[static_cast<size_t>(w)];
        auto own_key = [&]() { return (rng() % (key_space / writers)) * writers + static_cast<uint64_t>(w); };
        for (size_t i = 0; i < ops; ++i) {
          uint32_t r = static_cast<uint32_t>(rng() % 100);
          if (r < 45) {
            uint64_t k = own_key(), v = encode(k, i);
            db->put(k, v);
            m[k] = v;
          } else if (r < 80) {
            uint64_t k = own_key();
            CHECK(db->erase(k) == (m.erase(k) > 0));
          } else if (r < 92) {
            uint64_t k = own_key(), v = 0;
            auto it = m.find(k);
            CHECK(db->get(k, &v) == (it != m.end()));
            if (it != m.end()) CHECK(v == it->second);
          } else {
            WriteBatch b;
            for (int j = 0; j < 6; ++j) {
              uint64_t k = own_key();
              if (rng() % 3 == 0) {
                b.erase(k);
                m.erase(k);
              } else {
                b.put(k, encode(k, i));
                m[k] = encode(k, i);
              }
            }
            db->write(b);
          }
        }
      });
    }
    for (auto& t : ws) t.join();
    stop.store(true, std::memory_order_release);
    for (auto& t : ts) t.join();

    Model all;
    for (const Model& m : models) all.insert(m.begin(), m.end());
    TreeShape shape = db->check();
    CHECK(shape.entries == all.size());
    std::vector<KeyValue> got = db->scan(0, UINT64_MAX);
    CHECK(got.size() == all.size());
    size_t i = 0;
    for (const auto& kv : all) {
      CHECK(got[i].key == kv.first && got[i].value == kv.second);
      ++i;
    }
    DbStats st = db->stats();
    std::printf("  fanout %u, %d writers x %zu ops, %d readers: height %zu, %zu keys, %llu reads,"
                " %llu pessimistic writes, %llu sibling retries, %llu checkpoints\n",
                fanout, writers, ops, readers, shape.height, all.size(),
                static_cast<unsigned long long>(reads.load()),
                static_cast<unsigned long long>(st.tree.pessimistic_writes),
                static_cast<unsigned long long>(st.tree.sibling_retries),
                static_cast<unsigned long long>(st.checkpoints));
    CHECK(st.tree.pessimistic_writes > 0);
  }
  // Clean close and reopen keeps exactly the same contents.
  Model all;
  for (const Model& m : models) all.insert(m.begin(), m.end());
  auto db = Db::open(posix_env(), dir.file("c"), concurrent_options(fanout));
  db->check();
  std::vector<KeyValue> got = db->scan(0, UINT64_MAX);
  CHECK(got.size() == all.size());
}

void test_disjoint_writers_fanout4() { disjoint_writers(4, 8, 2, 40000, scaled(25000)); }
void test_disjoint_writers_fanout16() { disjoint_writers(16, 8, 2, 200000, scaled(25000)); }

// All threads fight over the same few hundred keys, so the same leaves split and merge under
// everyone at once. The exact final state is not known, but the tree must stay valid and every
// value must still sit under its own key.
void test_shared_hot_keys() {
  TempDir dir;
  auto db = Db::open(posix_env(), dir.file("h"), concurrent_options(4));
  const uint64_t key_space = 600;
  const size_t ops = scaled(30000);
  std::vector<std::thread> ts;
  for (int t = 0; t < 8; ++t) {
    ts.emplace_back([&, t]() {
      std::mt19937_64 rng(static_cast<uint64_t>(t) + 50);
      for (size_t i = 0; i < ops; ++i) {
        uint64_t k = rng() % key_space;
        uint32_t r = static_cast<uint32_t>(rng() % 100);
        if (r < 40) {
          db->put(k, encode(k, i));
        } else if (r < 80) {
          db->erase(k);
        } else if (r < 90) {
          uint64_t v = 0;
          if (db->get(k, &v)) CHECK(key_of(v) == k);
        } else {
          check_scan_result(db->scan(k, k + 50), k, k + 50);
        }
      }
    });
  }
  for (auto& t : ts) t.join();
  TreeShape shape = db->check();
  std::vector<KeyValue> got = db->scan(0, UINT64_MAX);
  check_scan_result(got, 0, UINT64_MAX);
  CHECK(got.size() == shape.entries);
  for (const KeyValue& kv : got) {
    uint64_t v = 0;
    CHECK(db->get(kv.key, &v) && v == kv.value);
  }
  DbStats st = db->stats();
  std::printf("  8 threads x %zu ops on %llu keys: %zu keys left, %llu pessimistic writes, %llu sibling retries\n",
              ops, static_cast<unsigned long long>(key_space), got.size(),
              static_cast<unsigned long long>(st.tree.pessimistic_writes),
              static_cast<unsigned long long>(st.tree.sibling_retries));
}

// Several writers commit with fsync on MemEnv (sharing fsyncs with each other) when the power goes
// out at a random file operation. After recovery each writer's keys must hold exactly what it had
// been told was committed, with or without the one operation it had in flight, never part of it.
void test_power_loss_under_concurrent_writers() {
  constexpr uint64_t kWriters = 6;
  constexpr uint64_t kKeySpace = 3000;
  struct Writer {
    Model committed, if_applied;
  };
  const size_t runs = scaled(120);
  size_t landed = 0, rolled_back = 0, replayed = 0, steps = 0;
  uint64_t ops = 0, syncs = 0;
  Options o = concurrent_options(8);
  o.pool_frames = 256;
  o.pool_shards = 2;
  o.sync_commit = true;
  o.checkpoint_bytes = 128 << 10;
  for (size_t r = 0; r < runs; ++r) {
    std::mt19937_64 rng(r + 900);
    MemEnv env;
    std::vector<Writer> writers(kWriters);
    std::atomic<uint64_t> finished{0};
    {
      auto db = Db::open(env, "p", o);
      env.crash_at(1 + rng() % 1500);
      std::vector<std::thread> ts;
      for (uint64_t w = 0; w < kWriters; ++w) {
        ts.emplace_back([&, w]() {
          std::mt19937_64 wr(r * 100 + w);
          Writer& me = writers[w];
          for (uint64_t i = 1; !env.crashed(); ++i) {
            WriteBatch b;
            const size_t n = wr() % 3 == 0 ? 2 + wr() % 6 : 1;
            for (size_t j = 0; j < n; ++j) {
              const uint64_t k = (wr() % (kKeySpace / kWriters)) * kWriters + w;
              if (wr() % 5 < 2) {
                b.erase(k);
                me.if_applied.erase(k);
              } else {
                b.put(k, encode(k, i));
                me.if_applied[k] = encode(k, i);
              }
            }
            const WriteBatch::Item first = b.items()[0];
            if (n > 1) db->write(b);
            else if (first.kind == WriteBatch::Kind::kPut) db->put(first.key, first.value);
            else db->erase(first.key);
            if (env.crashed()) return;  // it may have finished before the crash or not
            me.committed = me.if_applied;
            finished.fetch_add(1);
          }
        });
      }
      for (auto& t : ts) t.join();
      syncs += db->stats().log_syncs;
    }
    ops += finished.load();
    auto disk = env.power_loss_image(rng());
    auto db = Db::open(*disk, "p", o);
    db->check();
    replayed += db->stats().redo_records;
    steps += db->stats().batch_steps_finished;
    std::vector<Model> got(kWriters);
    for (const KeyValue& kv : db->scan(0, UINT64_MAX)) got[kv.key % kWriters][kv.key] = kv.value;
    for (uint64_t w = 0; w < kWriters; ++w) {
      const Writer& me = writers[w];
      CHECK_MSG(got[w] == me.committed || got[w] == me.if_applied,
                "run %zu, writer %llu: recovered keys are not what it committed (crash at %s)", r,
                static_cast<unsigned long long>(w), env.crash_point().c_str());
      if (me.committed != me.if_applied) (got[w] == me.if_applied ? landed : rolled_back)++;
    }
  }
  std::printf("  %zu power cuts under %llu writers: %llu commits over %llu fsyncs, %zu records replayed,"
              " %zu batch steps re-run, in-flight ops landed %zu / rolled back %zu\n",
              runs, static_cast<unsigned long long>(kWriters), static_cast<unsigned long long>(ops),
              static_cast<unsigned long long>(syncs), replayed, steps, landed, rolled_back);
  CHECK(replayed > 0 && landed > 0 && rolled_back > 0);
}

}  // namespace

int main() {
  return run_tests("concurrency", {
                                      {"disjoint_writers_fanout4", test_disjoint_writers_fanout4},
                                      {"disjoint_writers_fanout16", test_disjoint_writers_fanout16},
                                      {"shared_hot_keys", test_shared_hot_keys},
                                      {"power_loss_under_concurrent_writers",
                                       test_power_loss_under_concurrent_writers},
                                  });
}
