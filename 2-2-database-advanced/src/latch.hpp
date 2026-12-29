// Locks built on one atomic word.
//
// Every operation passes through the anchor and root pages, so the locks on their frames and
// buffer-pool shards are taken by every thread. With std::mutex (and libc++'s std::shared_mutex,
// which is a mutex plus two condition variables) contended waits on macOS go to the kernel, and
// profiling showed most of the time spent there. These locks stay in user space: waiters spin
// briefly, then yield, then sleep.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>

namespace kvdb {

inline void backoff_pause(int i) {
  if (i < 64) {
#if defined(__aarch64__)
    __asm__ __volatile__("yield");
#elif defined(__x86_64__)
    __asm__ __volatile__("pause");
#endif
  } else if (i < 1024) {
    std::this_thread::yield();
  } else {
    std::this_thread::sleep_for(std::chrono::microseconds(20));
  }
}

// Mutual exclusion for short critical sections (usable with std::lock_guard / unique_lock).
class SpinMutex {
 public:
  void lock() {
    for (int i = 0;; ++i) {
      if (!locked_.load(std::memory_order_relaxed) && !locked_.exchange(true, std::memory_order_acquire)) return;
      backoff_pause(i);
    }
  }
  bool try_lock() {
    return !locked_.load(std::memory_order_relaxed) && !locked_.exchange(true, std::memory_order_acquire);
  }
  void unlock() { locked_.store(false, std::memory_order_release); }

 private:
  std::atomic<bool> locked_{false};
};

// Reader-writer latch for page frames. A reader adds one to a counter and is done unless a
// writer holds or waits for the latch, in which case it takes the one back and waits. (A
// compare-and-swap loop here made readers of the root page fail each other's updates.) A
// waiting writer sets a flag that keeps new readers out, so a stream of readers cannot starve it.
class Latch {
 public:
  void lock_shared() {
    for (int i = 0;;) {
      uint32_t s = state_.fetch_add(1, std::memory_order_acquire);
      if ((s & (kWriter | kWriterWaiting)) == 0) return;
      state_.fetch_sub(1, std::memory_order_relaxed);
      while ((state_.load(std::memory_order_relaxed) & (kWriter | kWriterWaiting)) != 0) backoff_pause(i++);
    }
  }

  void unlock_shared() { state_.fetch_sub(1, std::memory_order_release); }

  bool try_lock() {
    uint32_t s = state_.load(std::memory_order_relaxed);
    return (s & ~kWriterWaiting) == 0 &&
           state_.compare_exchange_strong(s, kWriter, std::memory_order_acquire, std::memory_order_relaxed);
  }

  void lock() {
    for (int i = 0;; ++i) {
      uint32_t s = state_.load(std::memory_order_relaxed);
      if ((s & ~kWriterWaiting) == 0) {
        if (state_.compare_exchange_weak(s, kWriter, std::memory_order_acquire, std::memory_order_relaxed)) return;
        continue;
      }
      if ((s & kWriterWaiting) == 0) state_.fetch_or(kWriterWaiting, std::memory_order_relaxed);
      backoff_pause(i);
    }
  }

  // Only the writer bit is cleared: readers that are backing out may still have their one added.
  void unlock() { state_.fetch_sub(kWriter, std::memory_order_release); }

 private:
  static constexpr uint32_t kWriter = 1u << 31;
  static constexpr uint32_t kWriterWaiting = 1u << 30;

  std::atomic<uint32_t> state_{0};
};

}  // namespace kvdb
