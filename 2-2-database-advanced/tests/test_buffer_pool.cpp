// Buffer pool: LRU eviction order, write-back of dirty pages only, pinned pages staying put,
// checksums, the write-ahead rule on eviction, and data surviving a close and reopen.
#include <random>

#include "buffer_pool.hpp"
#include "check.hpp"
#include "db.hpp"
#include "mem_env.hpp"
#include "wal.hpp"

using namespace kvdb;

namespace {

// Fills a frame with content that depends only on (id, salt), as a valid leaf page.
void stamp(Frame* f, PageId id, uint64_t salt) {
  std::memset(f->data, 0, kPageSize);
  hdr(f->data)->self = id;
  hdr(f->data)->kind = static_cast<uint16_t>(PageKind::kLeaf);
  hdr(f->data)->count = 20;
  for (uint64_t i = 0; i < 20; ++i) slots(f->data)[i] = Entry{id * 1000 + i, salt ^ (id * 31 + i)};
}

bool has_stamp(const Frame* f, PageId id, uint64_t salt) {
  if (hdr(f->data)->self != id || hdr(f->data)->count != 20) return false;
  for (uint64_t i = 0; i < 20; ++i) {
    const Entry& e = slots(f->data)[i];
    if (e.key != id * 1000 + i || e.value != (salt ^ (id * 31 + i))) return false;
  }
  return true;
}

void test_lru_order() {
  MemEnv env;
  auto file = env.open("p");
  BufferPool pool(*file, 3, 1);
  for (PageId id : {10u, 11u, 12u}) {
    Frame* f = pool.pin_new(id);
    stamp(f, id, 1);
    pool.unpin(f, true);
  }
  pool.unpin(pool.pin(10), false);  // 10 is now the most recently used; 11 the least
  Frame* f13 = pool.pin_new(13);
  CHECK(!pool.resident(11));
  CHECK(pool.resident(10) && pool.resident(12) && pool.resident(13));
  PoolStats s = pool.stats();
  CHECK(s.evictions == 1 && s.page_writes == 1);  // 11 was dirty, so it went to disk
  stamp(f13, 13, 1);
  pool.unpin(f13, true);

  Frame* f11 = pool.pin(11);  // miss: read back from the file, evicting 12
  CHECK(has_stamp(f11, 11, 1));
  pool.unpin(f11, false);
  CHECK(!pool.resident(12));
  s = pool.stats();
  CHECK(s.misses == 5 && s.page_reads == 1 && s.evictions == 2 && s.page_writes == 2);
}

void test_clean_pages_are_not_written() {
  MemEnv env;
  auto file = env.open("p");
  {
    BufferPool pool(*file, 4, 1);
    for (PageId id = 0; id < 4; ++id) {
      Frame* f = pool.pin_new(id);
      stamp(f, id, 2);
      pool.unpin(f, true);
    }
    pool.flush_all();
    CHECK(pool.stats().page_writes == 4);
  }
  BufferPool pool(*file, 2, 1);
  for (int round = 0; round < 3; ++round) {
    for (PageId id = 0; id < 4; ++id) {
      Frame* f = pool.pin(id);
      CHECK(has_stamp(f, id, 2));
      pool.unpin(f, false);
    }
  }
  PoolStats s = pool.stats();
  CHECK(s.evictions >= 10 && s.page_writes == 0);
}

void test_pinned_pages_stay() {
  MemEnv env;
  auto file = env.open("p");
  BufferPool pool(*file, 2, 1, /*pin_wait_ms=*/50);
  Frame* a = pool.pin_new(1);
  Frame* b = pool.pin_new(2);
  bool threw = false;
  try {
    pool.pin_new(3);
  } catch (const DbError&) {
    threw = true;
  }
  CHECK(threw);
  CHECK(pool.resident(1) && pool.resident(2));
  pool.unpin(a, false);
  pool.unpin(pool.pin_new(3), false);  // now 1 can go
  CHECK(!pool.resident(1) && pool.resident(2));
  pool.unpin(b, false);
}

void test_pages_survive_reopen() {
  TempDir dir;
  const std::string path = dir.file("pages.db");
  const PageId pages = 500;
  {
    auto file = posix_env().open(path);
    BufferPool pool(*file, 8, 2);
    for (PageId id = 0; id < pages; ++id) {
      Frame* f = pool.pin_new(id);
      stamp(f, id, 3);
      pool.unpin(f, true);
    }
    CHECK(pool.stats().evictions >= pages - 8);
    pool.flush_all();
  }
  auto file = posix_env().open(path);
  CHECK(file->size() == uint64_t{pages} * kPageSize);
  BufferPool pool(*file, 8, 2);
  std::mt19937 rng(5);
  for (int i = 0; i < 2000; ++i) {
    PageId id = rng() % pages;
    Frame* f = pool.pin(id);
    CHECK(has_stamp(f, id, 3));
    pool.unpin(f, false);
  }
}

void test_checksum_catches_damage() {
  MemEnv env;
  auto file = env.open("p");
  {
    BufferPool pool(*file, 2, 1);
    Frame* f = pool.pin_new(7);
    stamp(f, 7, 4);
    pool.unpin(f, true);
    pool.flush_all();
  }
  env.poke("p", 7 * kPageSize + 100, {0xAB});
  BufferPool pool(*file, 2, 1);
  bool threw = false;
  try {
    pool.pin(7);
  } catch (const DbError&) {
    threw = true;
  }
  CHECK(threw);
  pool.set_recovery_mode(true);  // during recovery the page comes back blank and is reported
  Frame* f = pool.pin(7);
  CHECK(all_zero(f->data));
  pool.unpin(f, false);
  CHECK(pool.damaged_pages() == std::set<PageId>{7});
}

void test_eviction_obeys_write_ahead_rule() {
  MemEnv env;
  Wal wal(env, "w");
  auto file = env.open("p");
  BufferPool pool(*file, 2, 1);
  pool.attach_wal(&wal);
  Lsn end = wal.append(RecordType::kPageImages, 16, [](unsigned char* p) { std::memset(p, 0, 16); });
  CHECK(wal.durable_lsn() < end);
  Frame* f = pool.pin_new(5);
  stamp(f, 5, 6);
  hdr(f->data)->lsn = end;
  pool.unpin(f, true);
  pool.unpin(pool.pin_new(6), false);
  pool.unpin(pool.pin_new(7), false);  // evicts 5, which first forces the log out to `end`
  CHECK(!pool.resident(5));
  CHECK(wal.durable_lsn() >= end);
}

void test_database_reopen_with_small_pool() {
  TempDir dir;
  Options o;
  o.pool_frames = 32;
  o.pool_shards = 2;
  o.sync_commit = false;
  const uint64_t n = scaled(60000);
  {
    auto db = Db::open(posix_env(), dir.file("r"), o);
    for (uint64_t i = 0; i < n; ++i) db->put(i * 7919 % (n * 3), i);
    DbStats s = db->stats();
    CHECK(s.pool.evictions > 1000 && s.pool.page_writes > 0);
    std::printf("  %zu keys through 32 frames: %llu evictions, %llu page writes\n", static_cast<size_t>(n),
                static_cast<unsigned long long>(s.pool.evictions),
                static_cast<unsigned long long>(s.pool.page_writes));
  }
  auto db = Db::open(posix_env(), dir.file("r"), o);
  CHECK(db->stats().redo_records == 0);  // the clean close left nothing to replay
  CHECK(db->check().entries == n);
  for (uint64_t i = 0; i < n; ++i) {
    uint64_t v = 0;
    CHECK(db->get(i * 7919 % (n * 3), &v) && v == i);
  }
}

}  // namespace

int main() {
  return run_tests("buffer_pool", {
                                      {"lru_order", test_lru_order},
                                      {"clean_pages_are_not_written", test_clean_pages_are_not_written},
                                      {"pinned_pages_stay", test_pinned_pages_stay},
                                      {"pages_survive_reopen", test_pages_survive_reopen},
                                      {"checksum_catches_damage", test_checksum_catches_damage},
                                      {"eviction_obeys_write_ahead_rule", test_eviction_obeys_write_ahead_rule},
                                      {"database_reopen_with_small_pool", test_database_reopen_with_small_pool},
                                  });
}
