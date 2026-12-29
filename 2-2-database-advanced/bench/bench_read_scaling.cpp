// How much reads lose by sharing: compares threads reading one shared database with threads that
// each read a database of their own. Both run the same code on the same data size. The result does
// not say which shared part costs how much (latch words, shard locks, statistics counters).
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include "db.hpp"
#include "run_info.hpp"

using namespace kvdb;

namespace {

constexpr uint64_t kKeys = 200000;
constexpr uint64_t kReadsPerThread = 2000000;
constexpr int kMaxThreads = 4;  // the performance cores of an M4
constexpr int kReps = 9;

double run(const std::vector<std::unique_ptr<Db>>& dbs, bool shared, int threads, int rep) {
  std::vector<std::thread> ts;
  auto start = std::chrono::steady_clock::now();
  for (int t = 0; t < threads; ++t) {
    ts.emplace_back([&, t]() {
      Db& db = *dbs[shared ? 0 : static_cast<size_t>(t)];
      std::mt19937_64 rng(static_cast<uint64_t>(rep * 100 + t));
      uint64_t found = 0, value;
      for (uint64_t i = 0; i < kReadsPerThread; ++i) found += db.get(rng() % kKeys, &value);
      if (found != kReadsPerThread) std::abort();
    });
  }
  for (auto& t : ts) t.join();
  double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  return static_cast<double>(kReadsPerThread * static_cast<uint64_t>(threads)) / secs;
}

}  // namespace

int main(int argc, char** argv) {
  const std::string dir =
      std::filesystem::temp_directory_path().string() + "/kvdb-reads-" + std::to_string(::getpid());
  std::filesystem::create_directories(dir);
  std::vector<std::unique_ptr<Db>> dbs;
  for (int d = 0; d < kMaxThreads; ++d) {
    Options o;
    o.pool_shards = 64;
    o.sync_commit = false;
    dbs.push_back(Db::open(posix_env(), dir + "/" + std::to_string(d), o));
    std::vector<uint64_t> keys(kKeys);
    for (uint64_t i = 0; i < kKeys; ++i) keys[i] = i;
    std::shuffle(keys.begin(), keys.end(), std::mt19937_64(static_cast<uint64_t>(d)));
    for (uint64_t k : keys) dbs.back()->put(k, k);
  }
  print_run_info(argc, argv);
  std::printf("keys %llu, reps %d, reads per thread %llu; reads/s as median (min-max)\n\n",
              static_cast<unsigned long long>(kKeys), kReps,
              static_cast<unsigned long long>(kReadsPerThread));
  std::printf("| threads | one shared database | one database per thread |\n|---:|---:|---:|\n");
  for (int threads = 1; threads <= kMaxThreads; threads *= 2) {
    std::vector<double> v[2];
    for (int rep = 0; rep < kReps; ++rep) {
      for (int s = 0; s < 2; ++s) v[s].push_back(run(dbs, s == 0, threads, rep));
    }
    std::printf("| %d |", threads);
    for (auto& x : v) {
      std::sort(x.begin(), x.end());
      std::printf(" %.0f (%.0f-%.0f) |", x[kReps / 2], x.front(), x.back());
    }
    std::printf("\n");
  }
  dbs.clear();
  std::filesystem::remove_all(dir);
  return 0;
}
