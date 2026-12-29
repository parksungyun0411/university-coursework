// Single-threaded tree behaviour: random inserts, deletes, point reads and range scans are
// compared with std::map, and the structural invariants are checked along the way.
#include <algorithm>
#include <map>
#include <random>

#include "check.hpp"
#include "db.hpp"

using namespace kvdb;

namespace {

using Model = std::map<uint64_t, uint64_t>;

Options tree_options(uint16_t fanout, size_t frames) {
  Options o;
  o.leaf_max = fanout;
  o.inner_max = fanout;
  o.pool_frames = frames;
  o.pool_shards = 4;
  o.sync_commit = false;  // durability is covered by test_wal
  return o;
}

void expect_contents(Db& db, const Model& model) {
  std::vector<KeyValue> all = db.scan(0, UINT64_MAX);
  CHECK_MSG(all.size() == model.size(), "tree has %zu entries, model %zu", all.size(), model.size());
  size_t i = 0;
  for (const auto& kv : model) {
    CHECK(all[i].key == kv.first && all[i].value == kv.second);
    ++i;
  }
}

void expect_range(Db& db, const Model& model, uint64_t lo, uint64_t hi, size_t limit) {
  std::vector<KeyValue> want;
  if (lo <= hi) {
    for (auto it = model.lower_bound(lo); it != model.end() && it->first <= hi && want.size() < limit; ++it) {
      want.push_back(KeyValue{it->first, it->second});
    }
  }
  CHECK(db.scan(lo, hi, limit) == want);
}

// Three phases (mostly inserts, mixed, mostly deletes) so the tree grows, churns and shrinks.
void random_against_map(uint16_t fanout, uint64_t key_space, size_t ops_per_phase, size_t frames,
                        uint64_t seed) {
  TempDir dir;
  auto db = Db::open(posix_env(), dir.file("t"), tree_options(fanout, frames));
  Model model;
  std::mt19937_64 rng(seed);
  const int insert_share[3] = {70, 45, 15};
  size_t max_height = 0, checks = 0;
  for (int phase = 0; phase < 3; ++phase) {
    for (size_t i = 0; i < ops_per_phase; ++i) {
      uint64_t k = rng() % key_space;
      int r = static_cast<int>(rng() % 100);
      if (r < insert_share[phase]) {
        uint64_t v = rng();
        db->put(k, v);
        model[k] = v;
      } else if (r < 85) {
        bool had = model.erase(k) > 0;
        CHECK(db->erase(k) == had);
      } else if (r < 93) {
        uint64_t v = 0;
        auto it = model.find(k);
        CHECK(db->get(k, &v) == (it != model.end()));
        if (it != model.end()) CHECK(v == it->second);
      } else {
        uint64_t span = 1 + rng() % (key_space / 20 + 1);
        size_t limit = rng() % 3 == 0 ? 1 + rng() % 40 : SIZE_MAX;
        expect_range(*db, model, k, k + span, limit);
      }
      if (i % 1009 == 0) {
        TreeShape s = db->check();
        CHECK(s.entries == model.size());
        max_height = std::max(max_height, s.height);
        ++checks;
      }
    }
    db->check();
    expect_contents(*db, model);
  }
  std::printf("  fanout %u: max height %zu, %zu invariant checks, %zu keys left\n", fanout, max_height,
              checks, model.size());

  // Removing every key must shrink the tree back to one empty leaf and free all other pages.
  std::vector<uint64_t> keys;
  for (const auto& kv : model) keys.push_back(kv.first);
  std::shuffle(keys.begin(), keys.end(), rng);
  for (uint64_t k : keys) CHECK(db->erase(k));
  TreeShape s = db->check();
  CHECK(s.entries == 0 && s.height == 1);
  CHECK(s.free_pages + 3 == s.page_count);
  CHECK(db->stats().tree.pessimistic_writes > 0);
}

void test_random_fanout4() { random_against_map(4, 6000, scaled(40000), 256, 11); }
void test_random_fanout7() { random_against_map(7, 20000, scaled(40000), 256, 12); }
void test_random_full_pages() { random_against_map(254, 400000, scaled(150000), 128, 13); }

void test_sequential_orders() {
  for (int order = 0; order < 2; ++order) {
    TempDir dir;
    auto db = Db::open(posix_env(), dir.file("s"), tree_options(4, 256));
    const uint64_t n = scaled(5000);
    Model model;
    for (uint64_t i = 0; i < n; ++i) {
      uint64_t k = order == 0 ? i : n - 1 - i;
      db->put(k * 3, k);
      model[k * 3] = k;
    }
    db->check();
    expect_contents(*db, model);
    // delete in the same direction as the inserts, checking as the tree shrinks
    for (uint64_t i = 0; i < n; ++i) {
      uint64_t k = order == 0 ? i : n - 1 - i;
      CHECK(db->erase(k * 3));
      model.erase(k * 3);
      if (i % 97 == 0) db->check();
    }
    TreeShape s = db->check();
    CHECK(s.entries == 0 && s.height == 1);
  }
}

void test_edge_keys_and_ranges() {
  TempDir dir;
  auto db = Db::open(posix_env(), dir.file("e"), tree_options(4, 64));
  CHECK(db->scan(0, UINT64_MAX).empty());
  CHECK(!db->erase(5));
  uint64_t v = 0;
  CHECK(!db->get(0, &v));
  db->put(0, 1);
  db->put(UINT64_MAX, 2);
  db->put(UINT64_MAX - 1, 3);
  CHECK(db->get(UINT64_MAX, &v) && v == 2);
  CHECK(db->scan(10, 5).empty());          // lo > hi
  CHECK(db->scan(0, UINT64_MAX, 0).empty());  // limit 0
  std::vector<KeyValue> top = db->scan(UINT64_MAX - 1, UINT64_MAX);
  CHECK(top.size() == 2 && top[0].value == 3 && top[1].value == 2);
  db->put(0, 9);  // overwrite keeps one entry
  CHECK(db->get(0, &v) && v == 9);
  CHECK(db->check().entries == 3);
}

void test_batch_applies_in_order() {
  TempDir dir;
  auto db = Db::open(posix_env(), dir.file("b"), tree_options(4, 64));
  WriteBatch b;
  for (uint64_t k = 0; k < 50; ++k) b.put(k, k);
  b.erase(10);
  b.put(10, 100);  // later item wins
  b.put(11, 5);
  b.erase(11);
  db->write(b);
  uint64_t v = 0;
  CHECK(db->get(10, &v) && v == 100);
  CHECK(!db->get(11, &v));
  CHECK(db->check().entries == 49);
}

}  // namespace

int main() {
  return run_tests("tree", {
                               {"random_fanout4", test_random_fanout4},
                               {"random_fanout7", test_random_fanout7},
                               {"random_full_pages", test_random_full_pages},
                               {"sequential_orders", test_sequential_orders},
                               {"edge_keys_and_ranges", test_edge_keys_and_ranges},
                               {"batch_applies_in_order", test_batch_applies_in_order},
                           });
}
