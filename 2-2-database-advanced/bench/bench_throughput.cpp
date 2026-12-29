// Throughput with 1/2/4/8 threads on three workloads.
//
// Each repetition creates a fresh database, loads `keys` keys (the even numbers below 2*keys,
// in random order), then runs every workload at every thread count on it:
//   read   100% get of keys that exist
//   mixed  90% get, 5% put, 5% erase, keys uniform over [0, 2*keys)
//   write  50% put, 50% erase, keys uniform over [0, 2*keys)
//   sync   like write, but each put/erase waits until its log record is fsynced; threads that
//          wait at the same time share one fsync (group commit)
// The total operation count of a run is split evenly over its threads. In read/mixed/write,
// puts and erases do not wait for fsync (sync_commit = false); the log is still written, and
// checkpoints run when it passes 64 MiB. For sync the database is reopened with
// sync_commit = true. The buffer pool is large enough to hold the whole tree.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <sys/resource.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include "db.hpp"

using namespace kvdb;

namespace {

struct Config {
  std::vector<int> threads{1, 2, 4, 8};
  int reps = 5;
  uint64_t keys = 200000;
  uint64_t read_ops = 4000000;
  uint64_t mixed_ops = 2000000;
  uint64_t write_ops = 400000;
  uint64_t sync_ops = 40000;
};

std::string sysctl_string(const char* name) {
  char buf[256] = {};
  size_t len = sizeof(buf);
  if (sysctlbyname(name, buf, &len, nullptr, 0) != 0) return "?";
  return buf;
}

long long sysctl_int(const char* name) {
  long long v = 0;
  size_t len = sizeof(v);
  if (sysctlbyname(name, &v, &len, nullptr, 0) != 0) return -1;
  if (len == sizeof(int)) return *reinterpret_cast<int*>(&v);
  return v;
}

std::vector<int> parse_list(const char* s) {
  std::vector<int> out;
  std::string cur;
  for (const char* p = s;; ++p) {
    if (*p == ',' || *p == '\0') {
      if (!cur.empty()) out.push_back(std::atoi(cur.c_str()));
      cur.clear();
      if (*p == '\0') break;
    } else {
      cur += *p;
    }
  }
  return out;
}

enum class Workload { kRead, kMixed, kWrite, kSync };
const char* name_of(Workload w) {
  switch (w) {
    case Workload::kRead: return "read";
    case Workload::kMixed: return "mixed";
    case Workload::kWrite: return "write";
    default: return "sync";
  }
}

// Runs total_ops operations split over n threads; returns operations per second.
double run(Db& db, Workload w, int n, uint64_t total_ops, uint64_t keys, uint64_t seed) {
  std::atomic<int> ready{0};
  std::atomic<bool> go{false};
  std::vector<std::thread> ts;
  const uint64_t per_thread = total_ops / static_cast<uint64_t>(n);
  for (int t = 0; t < n; ++t) {
    ts.emplace_back([&, t]() {
      std::mt19937_64 rng(seed * 1000 + static_cast<uint64_t>(t));
      uint64_t sink = 0;
      ready.fetch_add(1);
      while (!go.load(std::memory_order_acquire)) {
      }
      for (uint64_t i = 0; i < per_thread; ++i) {
        uint64_t r = rng();
        if (w == Workload::kRead) {
          uint64_t v;
          sink += db.get((r % keys) * 2, &v);
          continue;
        }
        uint64_t k = (r >> 8) % (2 * keys);
        uint32_t pick = static_cast<uint32_t>(r & 0xFF) % 100;
        if (w == Workload::kMixed && pick < 90) {
          uint64_t v;
          sink += db.get(k, &v);
        } else if ((w == Workload::kMixed && pick < 95) || (w != Workload::kMixed && pick < 50)) {
          db.put(k, i);
        } else {
          sink += db.erase(k);
        }
      }
      if (sink == 0xFFFFFFFFFFFFFFFFull) std::printf("!");  // keep the reads from being optimised out
    });
  }
  while (ready.load() < n) {
  }
  auto start = std::chrono::steady_clock::now();
  go.store(true, std::memory_order_release);
  for (auto& th : ts) th.join();
  double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  return static_cast<double>(per_thread * static_cast<uint64_t>(n)) / secs;
}

double median(std::vector<double> v) {
  std::sort(v.begin(), v.end());
  size_t m = v.size() / 2;
  return v.size() % 2 ? v[m] : (v[m - 1] + v[m]) / 2;
}

}  // namespace

int main(int argc, char** argv) {
  Config cfg;
  std::string dir_arg;
  for (int i = 1; i + 1 < argc; i += 2) {
    std::string a = argv[i];
    if (a == "--threads") cfg.threads = parse_list(argv[i + 1]);
    else if (a == "--reps") cfg.reps = std::atoi(argv[i + 1]);
    else if (a == "--keys") cfg.keys = std::strtoull(argv[i + 1], nullptr, 10);
    else if (a == "--read-ops") cfg.read_ops = std::strtoull(argv[i + 1], nullptr, 10);
    else if (a == "--mixed-ops") cfg.mixed_ops = std::strtoull(argv[i + 1], nullptr, 10);
    else if (a == "--write-ops") cfg.write_ops = std::strtoull(argv[i + 1], nullptr, 10);
    else if (a == "--sync-ops") cfg.sync_ops = std::strtoull(argv[i + 1], nullptr, 10);
    else if (a == "--dir") dir_arg = argv[i + 1];
    else {
      std::fprintf(stderr, "unknown option %s\n", a.c_str());
      return 2;
    }
  }

  double load[3];
  getloadavg(load, 3);
  std::printf("machine: %s, %lld cores (%lld performance + %lld efficiency), %lld GiB, macOS %s\n",
              sysctl_string("machdep.cpu.brand_string").c_str(), sysctl_int("hw.ncpu"),
              sysctl_int("hw.perflevel0.physicalcpu"), sysctl_int("hw.perflevel1.physicalcpu"),
              sysctl_int("hw.memsize") >> 30, sysctl_string("kern.osproductversion").c_str());
  std::printf("load average at start: %.2f %.2f %.2f\n", load[0], load[1], load[2]);
  std::printf("keys %llu, reps %d, ops per run: read %llu, mixed %llu, write %llu, sync %llu\n",
              static_cast<unsigned long long>(cfg.keys), cfg.reps,
              static_cast<unsigned long long>(cfg.read_ops), static_cast<unsigned long long>(cfg.mixed_ops),
              static_cast<unsigned long long>(cfg.write_ops), static_cast<unsigned long long>(cfg.sync_ops));

  const std::string base = dir_arg.empty() ? std::filesystem::temp_directory_path().string() : dir_arg;
  const Workload workloads[] = {Workload::kRead, Workload::kMixed, Workload::kWrite, Workload::kSync};
  std::map<std::pair<int, int>, std::vector<double>> results;  // (workload, threads) -> ops/s
  auto bench_start = std::chrono::steady_clock::now();

  for (int rep = 0; rep < cfg.reps; ++rep) {
    std::string dir = base + "/kvdb-bench-" + std::to_string(::getpid()) + "-" + std::to_string(rep);
    std::filesystem::create_directories(dir);
    Options o;
    o.pool_frames = 16384;  // 64 MiB, holds the whole tree
    o.pool_shards = 64;
    o.sync_commit = false;
    {
      auto db = Db::open(posix_env(), dir + "/b", o);
      std::vector<uint64_t> keys(cfg.keys);
      for (uint64_t i = 0; i < cfg.keys; ++i) keys[i] = 2 * i;
      std::mt19937_64 rng(static_cast<uint64_t>(rep) + 1);
      std::shuffle(keys.begin(), keys.end(), rng);
      auto t0 = std::chrono::steady_clock::now();
      for (uint64_t k : keys) db->put(k, k);
      db->checkpoint();
      double load_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      TreeShape shape = db->check();
      std::printf("rep %d: loaded %zu keys in %.2f s (height %zu, %zu leaves)\n", rep, shape.entries, load_s,
                  shape.height, shape.leaves);
      for (Workload w : workloads) {
        if (w == Workload::kSync) {
          db.reset();  // clean close, then reopen with fsync on every commit
          Options so = o;
          so.sync_commit = true;
          db = Db::open(posix_env(), dir + "/b", so);
        }
        const uint64_t ops = w == Workload::kRead    ? cfg.read_ops
                             : w == Workload::kMixed ? cfg.mixed_ops
                             : w == Workload::kWrite ? cfg.write_ops
                                                     : cfg.sync_ops;
        // Start from a different thread count in each repetition so drift in the tree does
        // not always favour the same one.
        for (size_t j = 0; j < cfg.threads.size(); ++j) {
          int n = cfg.threads[(j + static_cast<size_t>(rep)) % cfg.threads.size()];
          DbStats before = db->stats();
          double ops_s = run(*db, w, n, ops, cfg.keys, static_cast<uint64_t>(rep * 100 + n));
          DbStats after = db->stats();
          results[{static_cast<int>(w), n}].push_back(ops_s);
          std::printf("  %-5s %d threads: %10.0f ops/s  (pessimistic writes %llu, sibling retries %llu,"
                      " checkpoints %llu, log fsyncs %llu)\n",
                      name_of(w), n, ops_s,
                      static_cast<unsigned long long>(after.tree.pessimistic_writes - before.tree.pessimistic_writes),
                      static_cast<unsigned long long>(after.tree.sibling_retries - before.tree.sibling_retries),
                      static_cast<unsigned long long>(after.checkpoints - before.checkpoints),
                      static_cast<unsigned long long>(after.log_syncs - before.log_syncs));
          std::fflush(stdout);
        }
      }
      db->check();
    }
    std::filesystem::remove_all(dir);
  }

  double total_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - bench_start).count();
  getloadavg(load, 3);
  struct rusage ru;
  getrusage(RUSAGE_SELF, &ru);
  std::printf("\nload average at end: %.2f %.2f %.2f, wall time %.0f s, peak RSS %.0f MiB\n", load[0], load[1],
              load[2], total_s, static_cast<double>(ru.ru_maxrss) / (1024.0 * 1024.0));
  std::printf("\n| workload | threads | median ops/s | min | max | vs 1 thread |\n");
  std::printf("|---|---:|---:|---:|---:|---:|\n");
  for (Workload w : workloads) {
    double one = 0;
    std::vector<int> sorted = cfg.threads;
    std::sort(sorted.begin(), sorted.end());
    for (int n : sorted) {
      const std::vector<double>& v = results[{static_cast<int>(w), n}];
      double med = median(v);
      if (n == sorted.front()) one = med;
      std::printf("| %s | %d | %.0f | %.0f | %.0f | %.2fx |\n", name_of(w), n, med,
                  *std::min_element(v.begin(), v.end()), *std::max_element(v.begin(), v.end()), med / one);
    }
  }
  return 0;
}
