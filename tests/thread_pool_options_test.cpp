/*
 * Copyright (c) The dispenso Authors.
 *
 * SPDX-License-Identifier: MIT
 */

// ThreadPoolOptions: the pool-level CPU priority and the thread start/stop hooks.

#include <dispenso/priority.h>
#include <dispenso/task_set.h>
#include <dispenso/thread_pool.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <type_traits>
#include <vector>

#include <gtest/gtest.h>

namespace {
// Counts of hook calls, checked per thread: each pool thread runs onThreadStart once, then
// onThreadStop once, and no task runs on it outside that window.
struct HookCounts {
  std::atomic<int> started{0};
  std::atomic<int> stopped{0};
  std::atomic<int> misordered{0};
  std::mutex mtx;
  std::vector<size_t> startIndices;
  std::vector<size_t> stopIndices;
};

// Per thread: 0 before onThreadStart, 1 between the hooks, 2 after onThreadStop.
thread_local int tlsHookState = 0;
thread_local size_t tlsIndex = ~size_t{0};

dispenso::ThreadPoolOptions countingOptions(HookCounts& counts) {
  dispenso::ThreadPoolOptions options;
  options.onThreadStart = [&counts](size_t index) {
    if (tlsHookState != 0) {
      counts.misordered.fetch_add(1);
    }
    tlsHookState = 1;
    tlsIndex = index;
    {
      std::lock_guard<std::mutex> lk(counts.mtx);
      counts.startIndices.push_back(index);
    }
    counts.started.fetch_add(1);
  };
  options.onThreadStop = [&counts](size_t index) {
    if (tlsHookState != 1 || tlsIndex != index) {
      counts.misordered.fetch_add(1);
    }
    tlsHookState = 2;
    {
      std::lock_guard<std::mutex> lk(counts.mtx);
      counts.stopIndices.push_back(index);
    }
    counts.stopped.fetch_add(1);
  };
  return options;
}

std::vector<size_t> iota(size_t n) {
  std::vector<size_t> v(n);
  for (size_t i = 0; i < n; ++i) {
    v[i] = i;
  }
  return v;
}

std::vector<size_t> sorted(std::vector<size_t> v) {
  std::sort(v.begin(), v.end());
  return v;
}
} // namespace

TEST(ThreadPoolOptions, DefaultsAreAnAggregate) {
  dispenso::ThreadPoolOptions options;
  EXPECT_FALSE(options.cpuPriority.has_value());
  EXPECT_FALSE(options.onThreadStart);
  EXPECT_FALSE(options.onThreadStop);
  // Default options behave as the plain constructor.
  std::atomic<int> ran(0);
  {
    dispenso::ThreadPool pool(2, dispenso::ThreadPoolOptions{});
    EXPECT_EQ(pool.numThreads(), 2);
    dispenso::TaskSet tasks(pool);
    for (int i = 0; i < 100; ++i) {
      tasks.schedule([&ran]() { ran.fetch_add(1); });
    }
  }
  EXPECT_EQ(ran.load(), 100);
}

// A second number is not a ThreadPoolOptions, so ThreadPool(n, {}) can only mean default options
// (before 2.0 it chose a poolLoadMultiplier of 0).
static_assert(
    !std::is_constructible_v<dispenso::ThreadPool, size_t, size_t>,
    "the load multiplier is set through ThreadPoolOptions");

TEST(ThreadPoolOptions, EmptyBracesAndLoadMultiplier) {
  EXPECT_EQ(dispenso::ThreadPoolOptions{}.poolLoadMultiplier, 32u);
  std::atomic<int> ran(0);
  {
    dispenso::ThreadPool pool(2, {});
    dispenso::TaskSet tasks(pool);
    for (int i = 0; i < 100; ++i) {
      tasks.schedule([&ran]() { ran.fetch_add(1); });
    }
  }
  // A small multiplier: schedule() runs work inline once more than numThreads() tasks are queued.
  dispenso::ThreadPoolOptions options;
  options.poolLoadMultiplier = 1;
  {
    dispenso::ThreadPool pool(2, options);
    dispenso::TaskSet tasks(pool);
    for (int i = 0; i < 100; ++i) {
      tasks.schedule([&ran]() { ran.fetch_add(1); });
    }
  }
  EXPECT_EQ(ran.load(), 200);
}

TEST(ThreadPoolOptions, HooksRunOncePerThread) {
  constexpr size_t kThreads = 4;
  HookCounts counts;
  {
    dispenso::ThreadPool pool(kThreads, countingOptions(counts));
    dispenso::TaskSet tasks(pool);
    for (int i = 0; i < 1000; ++i) {
      tasks.schedule([]() {}, dispenso::ForceQueuingTag());
    }
    tasks.wait();
  }
  // Every thread has stopped once the pool is destroyed.
  EXPECT_EQ(counts.started.load(), static_cast<int>(kThreads));
  EXPECT_EQ(counts.stopped.load(), static_cast<int>(kThreads));
  EXPECT_EQ(counts.misordered.load(), 0);
  EXPECT_EQ(sorted(counts.startIndices), iota(kThreads));
  EXPECT_EQ(sorted(counts.stopIndices), iota(kThreads));
}

TEST(ThreadPoolOptions, HooksRunOnPoolThreads) {
  const std::thread::id self = std::this_thread::get_id();
  std::atomic<int> onCaller(0);
  dispenso::ThreadPoolOptions options;
  options.onThreadStart = [&](size_t) {
    if (std::this_thread::get_id() == self) {
      onCaller.fetch_add(1);
    }
  };
  options.onThreadStop = options.onThreadStart;
  {
    dispenso::ThreadPool pool(3, options);
  }
  EXPECT_EQ(onCaller.load(), 0);
}

// The constructor returns once every thread's start hook has returned; a pool thread runs work
// only after its own has.
TEST(ThreadPoolOptions, WorkRunsAfterStartHook) {
  constexpr size_t kThreads = 4;
  constexpr int kTasks = 1000;
  std::atomic<int> hooksDone(0);
  std::atomic<int> early(0);
  std::atomic<int> ran(0);
  dispenso::ThreadPoolOptions options;
  options.onThreadStart = [&hooksDone](size_t) {
    // Slow, so that work scheduled meanwhile could reach the thread first.
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    tlsHookState = 1;
    hooksDone.fetch_add(1);
  };
  options.onThreadStop = [](size_t) { tlsHookState = 2; };
  {
    dispenso::ThreadPool pool(kThreads, options);
    EXPECT_EQ(hooksDone.load(), static_cast<int>(kThreads));
    // Queued directly on the pool: only pool threads run these.
    for (int i = 0; i < kTasks; ++i) {
      pool.schedule(
          [&]() {
            if (tlsHookState != 1) {
              early.fetch_add(1);
            }
            ran.fetch_add(1, std::memory_order_release);
          },
          dispenso::ForceQueuingTag());
    }
    while (ran.load(std::memory_order_acquire) < kTasks) {
      std::this_thread::yield();
    }
  }
  EXPECT_EQ(early.load(), 0);
}

// After a resize the pool's threads have all run the start hook; every thread that started also
// stops, by the pool's destruction at the latest.
TEST(ThreadPoolOptions, HooksAcrossResize) {
  HookCounts counts;
  {
    dispenso::ThreadPool pool(2, countingOptions(counts));
    for (dispenso::ssize_t n : {5, 1, 0, 3}) {
      pool.resize(n);
      EXPECT_EQ(pool.numThreads(), n);
      EXPECT_EQ(counts.started.load() - counts.stopped.load(), static_cast<int>(n));
      dispenso::TaskSet tasks(pool);
      std::atomic<int> ran(0);
      for (int i = 0; i < 100; ++i) {
        tasks.schedule([&ran]() { ran.fetch_add(1); }, dispenso::ForceQueuingTag());
      }
      tasks.wait();
      EXPECT_EQ(ran.load(), 100);
    }
  }
  EXPECT_EQ(counts.started.load(), counts.stopped.load());
  EXPECT_EQ(counts.misordered.load(), 0);
}

TEST(ThreadPoolOptions, NoThreadsNoHooks) {
  HookCounts counts;
  std::atomic<int> ran(0);
  {
    dispenso::ThreadPool pool(0, countingOptions(counts));
    dispenso::TaskSet tasks(pool);
    for (int i = 0; i < 10; ++i) {
      tasks.schedule([&ran]() { ran.fetch_add(1); });
    }
    tasks.wait();
  }
  EXPECT_EQ(ran.load(), 10);
  EXPECT_EQ(counts.started.load(), 0);
  EXPECT_EQ(counts.stopped.load(), 0);
}

// Pool threads run at the pool's level from their start hook on, where the OS lets a thread take
// that level; otherwise they keep the level they were created with.
TEST(ThreadPoolOptions, CpuPriorityAppliedBeforeStartHook) {
  constexpr size_t kThreads = 3;
  // Whether a new thread can take kLow here (FreeBSD has no per-thread kLow).
  bool supported = false;
  dispenso::CpuPriority created = dispenso::CpuPriority::kNormal;
  std::thread([&]() {
    created = dispenso::cpuPriority().level;
    supported = static_cast<bool>(dispenso::setCpuPriority(dispenso::CpuPriority::kLow));
  }).join();

  std::atomic<int> atLevel(0);
  std::atomic<int> atCreated(0);
  dispenso::ThreadPoolOptions options;
  options.cpuPriority = dispenso::CpuPriority::kLow;
  options.onThreadStart = [&](size_t) {
    const dispenso::CpuPriority level = dispenso::cpuPriority().level;
    if (level == dispenso::CpuPriority::kLow) {
      atLevel.fetch_add(1);
    }
    if (level == created) {
      atCreated.fetch_add(1);
    }
  };
  {
    dispenso::ThreadPool pool(kThreads, options);
  }
  if (supported) {
    EXPECT_EQ(atLevel.load(), static_cast<int>(kThreads));
  } else {
    EXPECT_EQ(atCreated.load(), static_cast<int>(kThreads));
  }
}

// Without a level, the pool's threads are left as the plain constructor leaves them: at the level
// a new thread gets.
TEST(ThreadPoolOptions, NoCpuPriorityLeavesThreadsAsCreated) {
  dispenso::CpuPriority created = dispenso::CpuPriority::kNormal;
  std::thread([&]() { created = dispenso::cpuPriority().level; }).join();

  std::atomic<int> atCreated(0);
  dispenso::ThreadPoolOptions options;
  options.onThreadStart = [&](size_t) {
    if (dispenso::cpuPriority().level == created) {
      atCreated.fetch_add(1);
    }
  };
  {
    dispenso::ThreadPool pool(2, options);
  }
  EXPECT_EQ(atCreated.load(), 2);
}

#if DISPENSO_DETAIL_CPLUSPLUS >= 202002L
TEST(ThreadPoolOptions, DesignatedInitializers) {
  std::atomic<int> started(0);
  {
    dispenso::ThreadPool pool(2, {.onThreadStart = [&started](size_t) { started.fetch_add(1); }});
  }
  EXPECT_EQ(started.load(), 2);
}
#endif // C++20
