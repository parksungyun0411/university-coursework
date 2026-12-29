// Minimal test harness: CHECK aborts with file and line, run_tests times each case.
#pragma once

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <unistd.h>
#include <vector>

#define CHECK(cond)                                                                  \
  do {                                                                               \
    if (!(cond)) {                                                                   \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      std::abort();                                                                  \
    }                                                                                \
  } while (0)

#define CHECK_MSG(cond, ...)                                                         \
  do {                                                                               \
    if (!(cond)) {                                                                   \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s: ", __FILE__, __LINE__, #cond); \
      std::fprintf(stderr, __VA_ARGS__);                                             \
      std::fprintf(stderr, "\n");                                                    \
      std::abort();                                                                  \
    }                                                                                \
  } while (0)

struct TestCase {
  const char* name;
  void (*fn)();
};

// Sanitizer builds set KVDB_TEST_SCALE below 1 to shorten the loops.
inline double test_scale() {
  const char* s = std::getenv("KVDB_TEST_SCALE");
  return s != nullptr ? std::atof(s) : 1.0;
}

inline size_t scaled(size_t n) {
  size_t v = static_cast<size_t>(static_cast<double>(n) * test_scale());
  return v < 1 ? 1 : v;
}

// A fresh directory under $TMPDIR, removed when the object goes away.
class TempDir {
 public:
  TempDir() {
    std::string base = std::filesystem::temp_directory_path().string() + "/kvdb-test-XXXXXX";
    std::vector<char> buf(base.begin(), base.end());
    buf.push_back('\0');
    if (::mkdtemp(buf.data()) == nullptr) {
      std::perror("mkdtemp");
      std::abort();
    }
    path_ = buf.data();
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  std::string file(const std::string& name) const { return path_ + "/" + name; }

 private:
  std::string path_;
};

inline int run_tests(const char* suite, const std::vector<TestCase>& tests) {
  for (const TestCase& t : tests) {
    auto start = std::chrono::steady_clock::now();
    t.fn();
    double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::printf("[ok] %s.%s (%.0f ms)\n", suite, t.name, ms);
    std::fflush(stdout);
  }
  std::printf("%s: %zu tests passed\n", suite, tests.size());
  return 0;
}
