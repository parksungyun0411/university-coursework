// Log format and crash recovery.
//
// The crash tests run a random workload on MemEnv, cut the power at a chosen file operation,
// rebuild the disk the way a power cut can leave it (synced bytes, a random subset of unsynced
// writes, the write in flight torn), restart, and compare the database with a model of what
// was committed. An operation in flight at the crash may land or not, but never in part.
//
// Two more groups cover what a simulated power cut does not: disk errors that the engine lives
// to see, and a real process killed with SIGKILL while it writes real files.
#include <csignal>
#include <map>
#include <random>
#include <sys/wait.h>

#include "check.hpp"
#include "db.hpp"
#include "mem_env.hpp"
#include "wal.hpp"

using namespace kvdb;

namespace {

using Model = std::map<uint64_t, uint64_t>;

// ---------------------------------------------------------------- log format

Lsn append_bytes(Wal& w, RecordType type, const std::vector<unsigned char>& body) {
  return w.append(type, body.size(), [&](unsigned char* p) { std::memcpy(p, body.data(), body.size()); });
}

std::vector<unsigned char> random_body(std::mt19937_64& rng) {
  std::vector<unsigned char> b(rng() % 300);
  for (auto& c : b) c = static_cast<unsigned char>(rng());
  return b;
}

void test_records_round_trip() {
  MemEnv env;
  std::mt19937_64 rng(1);
  std::vector<std::vector<unsigned char>> bodies;
  Lsn last = 0;
  {
    Wal w(env, "w");
    CHECK(w.read_intact_records().empty());
    for (int i = 0; i < 300; ++i) {
      bodies.push_back(random_body(rng));
      last = append_bytes(w, i % 2 ? RecordType::kBatch : RecordType::kPageImages, bodies.back());
    }
    w.sync_until(last);
  }
  Wal w(env, "w");
  std::vector<LogRecord> recs = w.read_intact_records();
  CHECK(recs.size() == bodies.size());
  for (size_t i = 0; i < recs.size(); ++i) {
    CHECK(recs[i].body == bodies[i]);
    CHECK(recs[i].end - recs[i].start == Wal::kRecordHeaderSize + bodies[i].size());
    if (i > 0) CHECK(recs[i].start == recs[i - 1].end);
  }
  CHECK(w.end_lsn() == last);
}

void test_damaged_tail_is_cut() {
  MemEnv env;
  std::mt19937_64 rng(2);
  std::vector<LogRecord> before;
  {
    Wal w(env, "w");
    Lsn end = 0;
    for (int i = 0; i < 50; ++i) end = append_bytes(w, RecordType::kBatch, random_body(rng));
    w.sync_until(end);
  }
  {
    Wal w(env, "w");
    before = w.read_intact_records();
  }
  // Flip one byte inside record 40: records 40..49 must be dropped and their bytes zeroed.
  const uint64_t header = 32;
  const uint64_t off = header + (before[40].start - before[0].start) + Wal::kRecordHeaderSize;
  std::vector<unsigned char> file = env.contents("w");
  env.poke("w", off, {static_cast<unsigned char>(file[off] ^ 0x5A)});
  {
    Wal w(env, "w");
    std::vector<LogRecord> recs = w.read_intact_records();
    CHECK(recs.size() == 40);
    CHECK(w.end_lsn() == before[39].end);
    std::vector<unsigned char> now = env.contents("w");
    const uint64_t cut = header + (before[39].end - before[0].start);
    for (uint64_t i = cut; i < now.size(); ++i) CHECK(now[i] == 0);
    Lsn end = append_bytes(w, RecordType::kPageImages, {1, 2, 3});
    w.sync_until(end);
  }
  Wal w(env, "w");
  std::vector<LogRecord> recs = w.read_intact_records();
  CHECK(recs.size() == 41);
  CHECK((recs.back().body == std::vector<unsigned char>{1, 2, 3}));
}

void test_unsynced_records_form_a_prefix() {
  std::mt19937_64 rng(3);
  for (int trial = 0; trial < 50; ++trial) {
    MemEnv env;
    std::vector<std::vector<unsigned char>> bodies;
    {
      Wal w(env, "w");
      Lsn end = 0;
      for (int i = 0; i < 20; ++i) {
        bodies.push_back(random_body(rng));
        end = append_bytes(w, RecordType::kBatch, bodies.back());
        if (i == 9) w.sync_until(end);
      }
      w.sync_until(end);   // write everything...
      env.crash_at(1);     // ...but the next mutating call is the crash
      bodies.push_back(random_body(rng));
      end = append_bytes(w, RecordType::kBatch, bodies.back());
      w.sync_until(end);
    }
    auto disk = env.power_loss_image(rng());
    Wal w(*disk, "w");
    std::vector<LogRecord> recs = w.read_intact_records();
    CHECK(recs.size() >= 20);  // the first 20 were synced before the crash
    for (size_t i = 0; i < recs.size(); ++i) CHECK(recs[i].body == bodies[i]);
  }
}

void test_reset_starts_empty_log() {
  MemEnv env;
  Lsn end;
  {
    Wal w(env, "w");
    end = append_bytes(w, RecordType::kBatch, {9, 9});
    w.sync_until(end);
    w.reset();
    CHECK(w.bytes_since_reset() == 0);
    CHECK(w.end_lsn() == end);  // LSNs keep growing across resets
  }
  Wal w(env, "w");
  CHECK(w.read_intact_records().empty());
  Lsn next = append_bytes(w, RecordType::kBatch, {1});
  CHECK(next > end);
}

// ---------------------------------------------------------------- crash recovery

Options crash_options() {
  Options o;
  o.leaf_max = 8;
  o.inner_max = 8;
  o.pool_frames = 32;  // small, so pages are evicted (and written) all the time
  o.pool_shards = 1;
  o.sync_commit = true;
  o.checkpoint_bytes = 96 << 10;
  o.pin_wait_ms = 100;
  return o;
}

Model dump(Db& db) {
  Model m;
  for (const KeyValue& kv : db.scan(0, UINT64_MAX)) m[kv.key] = kv.value;
  return m;
}

struct Outcome {
  Model committed;   // must be exactly what recovery finds, unless in_doubt
  Model if_applied;  // the other allowed result when the crash hit an operation in flight
  bool in_doubt = false;
  std::string phase;  // what the workload was doing when the power went out
};

// Runs `steps` random operations and stops at the crash. `on_batch_event` (if set) sees the
// engine's "batch-durable" and "batch-step" events.
Outcome run_workload(MemEnv& env, uint64_t seed, size_t steps,
                     const std::function<void(const std::string&)>& on_batch_event = nullptr) {
  Outcome out;
  std::mt19937_64 rng(seed);
  bool committed_before_crash = false;
  Options o = crash_options();
  o.on_event = [&](const char* event) {
    const std::string e = event;
    if (e == "batch-durable") committed_before_crash = !env.crashed();
    if (on_batch_event) on_batch_event(e);
  };
  auto db = Db::open(env, "t", o);
  if (env.crashed()) {
    out.phase = "open";
    return out;
  }
  Model& model = out.committed;
  for (size_t i = 0; i < steps; ++i) {
    Model next = model;
    std::string what;
    uint32_t r = static_cast<uint32_t>(rng() % 100);
    if (r < 40) {
      uint64_t k = rng() % 1500, v = rng();
      db->put(k, v);
      next[k] = v;
      what = "put";
    } else if (r < 65) {
      uint64_t k = rng() % 1500;
      db->erase(k);
      next.erase(k);
      what = "erase";
    } else if (r < 97) {
      WriteBatch b;
      size_t n = 2 + rng() % 11;
      for (size_t j = 0; j < n; ++j) {
        uint64_t k = rng() % 1500;
        if (rng() % 3 == 0) {
          b.erase(k);
          next.erase(k);
        } else {
          uint64_t v = rng();
          b.put(k, v);
          next[k] = v;
        }
      }
      committed_before_crash = false;
      db->write(b);
      what = "batch";
    } else {
      db->checkpoint();
      what = "checkpoint";
    }
    if (!env.crashed()) {
      model = std::move(next);
      continue;
    }
    if (what == "batch" && committed_before_crash) {
      model = std::move(next);  // the commit record was durable: the whole batch must survive
      out.phase = "batch applying after commit";
    } else {
      out.phase = what;
      if (next != model) {
        out.in_doubt = true;
        out.if_applied = std::move(next);
      }
    }
    return out;  // ~Db writes into the dead file system, which keeps none of it
  }
  out.phase = "close";
  return out;  // a crash can still come during the final checkpoint in ~Db
}

struct Tally {
  std::map<std::string, int> points;  // file operation that was cut
  std::map<std::string, int> phases;
  int landed = 0, rolled_back = 0, repaired_runs = 0, finished_steps = 0;
  void print(const char* name) const {
    std::printf("  %s:", name);
    for (const auto& kv : points) std::printf(" [%s] %d", kv.first.c_str(), kv.second);
    std::printf("\n   phases:");
    for (const auto& kv : phases) std::printf(" [%s] %d", kv.first.c_str(), kv.second);
    std::printf("\n   in-flight op landed %d / rolled back %d, runs with torn pages repaired %d,"
                " batch steps re-run %d\n",
                landed, rolled_back, repaired_runs, finished_steps);
  }
};

std::string op_kind(const std::string& point) {
  if (point.rfind("write t.db", 0) == 0) return "data page write";
  if (point.rfind("sync t.db", 0) == 0) return "data sync";
  if (point.rfind("write t.wal", 0) == 0) return "log write";
  if (point.rfind("sync t.wal", 0) == 0) return "log sync";
  if (point.rfind("rename", 0) == 0) return "log switch";
  if (point.rfind("after batch step", 0) == 0) return "between file operations";
  return point.empty() ? "no crash" : point;
}

// Restarts on the power-cut image and checks the result against the outcome.
void restart_and_verify(MemEnv& env, const Outcome& out, uint64_t seed, Tally* tally) {
  auto disk = env.power_loss_image(seed * 0x9E3779B97F4A7C15ull + 7);
  auto db = Db::open(*disk, "t", crash_options());
  db->check();
  Model got = dump(*db);
  if (out.in_doubt) {
    CHECK_MSG(got == out.committed || got == out.if_applied, "seed %llu: partial operation after crash (%s)",
              static_cast<unsigned long long>(seed), out.phase.c_str());
    (got == out.if_applied ? tally->landed : tally->rolled_back)++;
  } else {
    CHECK_MSG(got == out.committed, "seed %llu: committed state lost (%s, crash at %s)",
              static_cast<unsigned long long>(seed), out.phase.c_str(), env.crash_point().c_str());
  }
  DbStats st = db->stats();
  tally->repaired_runs += st.pages_repaired > 0;
  tally->finished_steps += static_cast<int>(st.batch_steps_finished);
  tally->points[op_kind(env.crash_point())]++;
  tally->phases[out.phase]++;

  // The recovered database must keep working and survive a clean restart.
  std::mt19937_64 rng(seed + 1);
  for (int i = 0; i < 50; ++i) {
    uint64_t k = rng() % 1500, v = rng();
    db->put(k, v);
    got[k] = v;
  }
  db.reset();
  auto again = Db::open(*disk, "t", crash_options());
  again->check();
  CHECK(dump(*again) == got);
}

// Crash at a random mutating call among those whose description contains filter.
Tally crash_runs(const char* name, const std::string& filter, size_t runs, uint64_t seed0) {
  const size_t steps = 250;
  Tally tally;
  for (size_t r = 0; r < runs; ++r) {
    const uint64_t seed = seed0 + r;
    uint64_t total;
    {
      MemEnv dry;
      run_workload(dry, seed, steps);
      total = dry.matching_calls(filter);
    }
    CHECK(total > 0);
    MemEnv env;
    env.crash_at(1 + (seed * 2654435761u) % total, filter);
    Outcome out = run_workload(env, seed, steps);
    CHECK(env.crashed());
    restart_and_verify(env, out, seed, &tally);
  }
  tally.print(name);
  return tally;
}

void test_crash_anywhere() { crash_runs("crash at any file operation", "", scaled(400), 1000); }
void test_crash_during_page_write() {
  Tally tally = crash_runs("crash while writing a data page", "write t.db", scaled(200), 2000);
  CHECK(tally.repaired_runs > 0);  // some writes really were torn and rebuilt from the log
}
void test_crash_during_log_io() { crash_runs("crash while writing or syncing the log", "t.wal", scaled(200), 3000); }

// Cuts the power after a batch's commit record became durable but before all of its steps
// ran: right after the commit, or after its first or second step.
void test_crash_after_batch_commit() {
  const size_t steps = 250;
  Tally tally;
  const size_t runs = scaled(150);
  int hit = 0;
  for (size_t r = 0; r < runs; ++r) {
    const uint64_t seed = 4000 + r;
    MemEnv env;
    std::mt19937_64 pick(seed);
    const int target = 1 + static_cast<int>(pick() % 60);
    const int after_steps = static_cast<int>(pick() % 3);  // 0, 1 or 2 (every batch has >= 2 steps)
    int commits = 0, steps_seen = -1;
    Outcome out = run_workload(env, seed, steps, [&](const std::string& e) {
      if (e == "batch-durable" && ++commits == target) steps_seen = 0;
      if (e == "batch-step" && steps_seen >= 0) ++steps_seen;
      if (steps_seen == after_steps) {
        env.crash_now("after batch step " + std::to_string(after_steps));
        steps_seen = -1;
      }
    });
    CHECK(env.crashed());
    hit += out.phase == "batch applying after commit";
    restart_and_verify(env, out, seed, &tally);
  }
  tally.print("crash after a batch commit");
  CHECK(hit == static_cast<int>(runs));
  CHECK(tally.finished_steps > 0);  // recovery really had to finish batches
}

// The process is killed while it syncs the log, and the power goes out while the next one recovers.
// The killed process left log records that can be read but are not durable. Recovery replays them,
// so it has to sync them before it writes a page that depends on them.
void test_power_cut_while_reopening_after_kill() {
  const size_t steps = 250;
  Tally tally;
  const size_t runs = scaled(400);
  for (size_t r = 0; r < runs; ++r) {
    const uint64_t seed = 5000 + r;
    uint64_t total;
    {
      MemEnv dry;
      run_workload(dry, seed, steps);
      total = dry.matching_calls("sync t.wal");
    }
    MemEnv env;
    env.crash_at(1 + (seed * 2654435761u) % total, "sync t.wal");
    Outcome out = run_workload(env, seed, steps);
    CHECK(env.crashed());
    {
      auto dry = env.process_kill_image(seed);
      auto db = Db::open(*dry, "t", crash_options());
      total = dry->mutating_calls();
    }
    auto killed = env.process_kill_image(seed);
    killed->crash_at(1 + (seed * 0x9E3779B97F4A7C15ull >> 32) % total);
    Db::open(*killed, "t", crash_options());
    CHECK(killed->crashed());
    restart_and_verify(*killed, out, seed, &tally);
  }
  tally.print("power cut while reopening after a kill");
}

// The same two failures while the database is being created, at every pair of file operations. No
// write has been acknowledged yet, but the files left behind must open as an empty database.
void test_power_cut_after_kill_while_creating() {
  size_t runs = 0, unusable = 0;
  std::string first;
  uint64_t kills;
  {
    MemEnv dry;
    auto db = Db::open(dry, "t", crash_options());
    kills = dry.mutating_calls();
  }
  for (uint64_t kill = 1; kill <= kills; ++kill) {
    MemEnv env;
    env.crash_at(kill);
    Db::open(env, "t", crash_options());
    CHECK(env.crashed());
    for (uint64_t cut = 1;; ++cut) {
      bool cut_while_open = true;
      for (uint64_t seed = 0; seed < scaled(40) && cut_while_open; ++seed) {
        auto killed = env.process_kill_image(seed);
        killed->crash_at(cut);
        auto reopened = Db::open(*killed, "t", crash_options());
        cut_while_open = killed->crashed();
        if (!cut_while_open) break;
        auto disk = killed->power_loss_image(seed);
        ++runs;
        try {
          auto db = Db::open(*disk, "t", crash_options());
          db->check();
          CHECK(dump(*db).empty());
          db->put(1, 10);
          CHECK((dump(*db) == Model{{1, 10}}));
        } catch (const DbError& e) {
          if (unusable++ == 0) {
            first = "killed at " + env.crash_point() + ", power cut at " + killed->crash_point() + ": " + e.what();
          }
        }
      }
      if (!cut_while_open) break;
    }
  }
  std::printf("  %zu runs over %llu kill points, %zu left a database that does not open\n", runs,
              static_cast<unsigned long long>(kills), unusable);
  CHECK_MSG(unusable == 0, "%s", first.c_str());
}

// Without sync on commit, a crash may lose recent operations, but what survives is always the
// result of the first k operations for some k, with batches whole.
void test_no_sync_keeps_a_prefix() {
  std::mt19937_64 rng(5);
  const size_t runs = scaled(150);
  int empty_prefix = 0, full = 0;
  for (size_t r = 0; r < runs; ++r) {
    MemEnv env;
    Options o = crash_options();
    o.sync_commit = false;
    std::vector<Model> states{Model{}};
    {
      auto db = Db::open(env, "t", o);
      for (int i = 0; i < 300; ++i) {
        Model next = states.back();
        if (rng() % 4 == 0) {
          WriteBatch b;
          for (int j = 0; j < 5; ++j) {
            uint64_t k = rng() % 800, v = rng();
            b.put(k, v);
            next[k] = v;
          }
          db->write(b);
        } else if (rng() % 3 == 0) {
          uint64_t k = rng() % 800;
          db->erase(k);
          next.erase(k);
        } else {
          uint64_t k = rng() % 800, v = rng();
          db->put(k, v);
          next[k] = v;
        }
        if (next != states.back()) states.push_back(std::move(next));
      }
      env.crash_at(1);  // power goes out at the next file operation (the close)
    }
    auto disk = env.power_loss_image(rng());
    auto db = Db::open(*disk, "t", o);
    db->check();
    Model got = dump(*db);
    bool found = false;
    for (size_t k = 0; k < states.size() && !found; ++k) found = got == states[k];
    CHECK_MSG(found, "run %zu: recovered state is not a prefix of the history", r);
    empty_prefix += got.empty();
    full += got == states.back();
  }
  std::printf("  %zu runs: %d recovered nothing, %d recovered everything, rest a shorter prefix\n", runs,
              empty_prefix, full);
}

// A write that finds nothing to change logs nothing, but it may rest on another thread's record
// that is not durable yet. It has to report that record, so that its caller waits for it too.
void test_unchanged_write_reports_what_it_saw() {
  MemEnv env;
  auto file = env.open("p");
  Wal wal(env, "w");
  BufferPool pool(*file, 64, 1);
  pool.attach_wal(&wal);
  BPlusTree tree(pool, wal);
  tree.format(4, 4);
  bool existed = false;
  const Lsn put = tree.put(7, 70, OpTag{});
  CHECK(put > wal.durable_lsn());
  CHECK(tree.put(7, 70, OpTag{}) >= put);
  const Lsn gone = tree.erase(7, OpTag{}, &existed);
  CHECK(existed && gone > put);
  CHECK(tree.erase(7, OpTag{}, &existed) >= gone);
  CHECK(!existed);
  CHECK(wal.end_lsn() == gone);  // neither repeat added a record
}

// One file operation fails, then the disk works again. Whatever was acknowledged before or after
// the error must survive a power cut, and the operation that hit the error must not be half done.
// Returns how many runs refused writes after the error.
size_t error_runs(const char* name, const std::string& filter, size_t runs, uint64_t seed0) {
  size_t refused = 0;
  for (size_t r = 0; r < runs; ++r) {
    const uint64_t seed = seed0 + r;
    uint64_t total;
    {
      MemEnv dry;
      run_workload(dry, seed, 250);
      total = dry.matching_calls(filter);
    }
    CHECK(total > 0);
    MemEnv env;
    env.fail_at(1 + (seed * 2654435761u) % total, filter);
    std::mt19937_64 rng(seed);
    Model model, next;
    bool failed = false, stopped = false;
    try {
      auto db = Db::open(env, "t", crash_options());
      for (int i = 0; i < 2000 && !failed; ++i) {
        WriteBatch b;
        const size_t n = 1 + rng() % 8;
        for (size_t j = 0; j < n; ++j) {
          uint64_t k = rng() % 1500, v = rng();
          if (rng() % 5 < 2) {
            b.erase(k);
            next.erase(k);
          } else {
            b.put(k, v);
            next[k] = v;
          }
        }
        const WriteBatch::Item first = b.items()[0];
        try {
          if (n > 1) db->write(b);
          else if (first.kind == WriteBatch::Kind::kPut) db->put(first.key, first.value);
          else db->erase(first.key);
          model = next;
        } catch (const DbError&) {
          failed = true;
        }
      }
      CHECK(failed);
      for (uint64_t k = 0; k < 20; ++k) {
        try {
          db->put(k * 71, k);
          CHECK_MSG(!stopped, "seed %llu: a write went through after the engine had stopped",
                    static_cast<unsigned long long>(seed));
          model[k * 71] = next[k * 71] = k;
        } catch (const DbError&) {
          stopped = true;
        }
      }
    } catch (const DbError&) {
      CHECK(model.empty());  // the error came while the database was being opened
      next.clear();
      stopped = true;
    }
    refused += stopped;
    auto disk = env.power_loss_image(seed);
    auto db = Db::open(*disk, "t", crash_options());
    db->check();
    Model got = dump(*db);
    CHECK_MSG(got == model || got == next, "seed %llu: wrong contents after an error in %s",
              static_cast<unsigned long long>(seed), name);
  }
  std::printf("  error in %s: %zu runs, %zu refused later writes until reopened\n", name, runs, refused);
  return refused;
}

void test_log_error_stops_writes() {
  const size_t runs = scaled(150);
  CHECK(error_runs("log write", "write t.wal", runs, 6000) == runs);
  CHECK(error_runs("log sync", "sync t.wal", runs, 7000) == runs);
  CHECK(error_runs("log switch", "rename t.wal", runs, 8000) == runs);
}

void test_data_file_error_loses_nothing() {
  const size_t runs = scaled(150);
  CHECK(error_runs("data sync", "sync t.db", runs, 9000) == runs);
  error_runs("data page write", "write t.db", runs, 10000);  // a failed eviction can be retried
}

// Operation i of a fixed random sequence, applied to the database, the model, or both.
void kill_test_op(uint64_t i, Db* db, Model* model) {
  std::mt19937_64 rng(i * 0x9E3779B97F4A7C15ull + 1);
  WriteBatch b;
  const size_t n = rng() % 3 == 0 ? 2 + rng() % 8 : 1;
  for (size_t j = 0; j < n; ++j) {
    const uint64_t k = rng() % 3000, v = rng();
    if (rng() % 5 < 2) b.erase(k);
    else b.put(k, v);
  }
  if (model != nullptr) {
    for (const WriteBatch::Item& it : b.items()) {
      if (it.kind == WriteBatch::Kind::kPut) (*model)[it.key] = it.value;
      else model->erase(it.key);
    }
  }
  if (db == nullptr) return;
  const WriteBatch::Item first = b.items()[0];
  if (n > 1) db->write(b);
  else if (first.kind == WriteBatch::Kind::kPut) db->put(first.key, first.value);
  else db->erase(first.key);
}

// A child process writes to real files and reports each finished operation through a pipe. The
// parent kills it at a random moment (sometimes while it is still recovering), reopens the
// database and expects every reported operation, plus at most the one that was in flight.
void test_killed_process_restarts() {
  TempDir dir;
  const std::string path = dir.file("k");
  std::mt19937_64 rng(77);
  Model model;
  uint64_t done = 0;  // operations known to be in the database
  size_t in_flight_landed = 0, replayed = 0;
  const size_t rounds = scaled(40);
  for (size_t r = 0; r < rounds; ++r) {
    int fds[2];
    CHECK(::pipe(fds) == 0);
    std::fflush(stdout);
    const pid_t child = ::fork();
    CHECK(child >= 0);
    if (child == 0) {
      ::close(fds[0]);
      auto db = Db::open(posix_env(), path, crash_options());
      for (uint64_t i = done;; ++i) {
        kill_test_op(i, db.get(), nullptr);
        const char ack = 1;
        if (::write(fds[1], &ack, 1) != 1) ::_exit(1);
      }
    }
    ::close(fds[1]);
    ::usleep(static_cast<useconds_t>(rng() % 30000));
    CHECK(::kill(child, SIGKILL) == 0);
    int status = 0;
    CHECK(::waitpid(child, &status, 0) == child);
    CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
    char acks[4096];
    for (ssize_t got; (got = ::read(fds[0], acks, sizeof(acks))) > 0;) {
      for (ssize_t j = 0; j < got; ++j) kill_test_op(done++, nullptr, &model);
    }
    ::close(fds[0]);

    auto db = Db::open(posix_env(), path, crash_options());
    db->check();
    replayed += db->stats().redo_records;
    const Model found = dump(*db);
    if (found != model) {
      kill_test_op(done++, nullptr, &model);
      ++in_flight_landed;
    }
    CHECK_MSG(found == model, "round %zu: contents do not match the reported operations", r);
  }
  std::printf("  %zu kills, %llu operations kept, %zu log records replayed, in-flight op landed %zu times\n",
              rounds, static_cast<unsigned long long>(done), replayed, in_flight_landed);
  CHECK(done > 0 && replayed > 0);
}

void test_missing_log_is_an_error() {
  MemEnv env;
  {
    auto db = Db::open(env, "t", crash_options());
    db->put(1, 1);
  }
  env.remove("t.wal");
  bool threw = false;
  try {
    Db::open(env, "t", crash_options());
  } catch (const DbError&) {
    threw = true;
  }
  CHECK(threw);
}

// The opposite loss. A log that has been through a checkpoint no longer holds the whole history, so
// the database must not open as if it were new, whether or not the log still has records in it.
void test_missing_data_file_is_an_error() {
  for (const bool closed : {true, false}) {
    MemEnv running;
    auto db = Db::open(running, "t", crash_options());
    db->put(1, 10);
    if (closed) db.reset();
    auto disk = running.process_kill_image(1);
    const std::vector<unsigned char> data = disk->contents("t.db"), log = disk->contents("t.wal");
    disk->remove("t.db");
    for (int attempt = 0; attempt < 2; ++attempt) {
      bool threw = false;
      try {
        Db::open(*disk, "t", crash_options());
      } catch (const DbError&) {
        threw = true;
      }
      CHECK_MSG(threw, "opened without its data file (%s)", closed ? "closed" : "killed");
      CHECK(disk->contents("t.wal") == log);
      CHECK(!disk->exists("t.db"));  // a refused open leaves no empty file behind
    }
    disk->open("t.db")->write_at(0, data.data(), data.size());  // nothing is lost once the file is back
    CHECK((dump(*Db::open(*disk, "t", crash_options())) == Model{{1, 10}}));
  }
}

}  // namespace

int main() {
  return run_tests("wal", {
                              {"records_round_trip", test_records_round_trip},
                              {"damaged_tail_is_cut", test_damaged_tail_is_cut},
                              {"unsynced_records_form_a_prefix", test_unsynced_records_form_a_prefix},
                              {"reset_starts_empty_log", test_reset_starts_empty_log},
                              {"crash_anywhere", test_crash_anywhere},
                              {"crash_during_page_write", test_crash_during_page_write},
                              {"crash_during_log_io", test_crash_during_log_io},
                              {"crash_after_batch_commit", test_crash_after_batch_commit},
                              {"power_cut_while_reopening_after_kill", test_power_cut_while_reopening_after_kill},
                              {"power_cut_after_kill_while_creating", test_power_cut_after_kill_while_creating},
                              {"no_sync_keeps_a_prefix", test_no_sync_keeps_a_prefix},
                              {"unchanged_write_reports_what_it_saw", test_unchanged_write_reports_what_it_saw},
                              {"log_error_stops_writes", test_log_error_stops_writes},
                              {"data_file_error_loses_nothing", test_data_file_error_loses_nothing},
                              {"killed_process_restarts", test_killed_process_restarts},
                              {"missing_log_is_an_error", test_missing_log_is_an_error},
                              {"missing_data_file_is_an_error", test_missing_data_file_is_an_error},
                          });
}
