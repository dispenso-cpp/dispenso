/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

// Fork-join entry points of ThreadPool (detail::ForkJoinAccess), below parallel_for.

#include <dispenso/thread_pool.h>

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

namespace {
using dispenso::detail::ForkJoinAccess;

struct ForkJoinCount {
  std::vector<std::atomic<int>> runs;
  std::atomic<int> outsiders{0};
  dispenso::ThreadPool* pool = nullptr;
  size_t numOwners = 0;
  explicit ForkJoinCount(size_t n) : runs(n) {}
};

void countSlot(void* ctx, size_t slot) {
  auto& c = *static_cast<ForkJoinCount*>(ctx);
  c.runs[slot].fetch_add(1, std::memory_order_relaxed);
  int32_t ring = dispenso::detail::PerPoolPerThreadInfo::ringIndex(c.pool);
  if (ring >= 0 && static_cast<size_t>(ring) >= c.numOwners) {
    c.outsiders.fetch_add(1, std::memory_order_relaxed);
  }
}
} // namespace

TEST(ThreadPool, ForkJoinRunsEverySlotOnce) {
  for (size_t poolSize : {1, 3, 16}) {
    dispenso::ThreadPool pool(poolSize);
    for (size_t numSlots : {2, 5, 16, 17, 64, 65, 200, 257, 512, 4097, 70000}) {
      for (size_t numOwners : {size_t{1}, size_t{2}, poolSize + 1, numSlots}) {
        if (numOwners > numSlots) {
          continue;
        }
        for (int rep = 0; rep < (numSlots > 1000 ? 3 : 20); ++rep) {
          ForkJoinCount c(numSlots);
          c.pool = &pool;
          c.numOwners = numOwners;
          ASSERT_TRUE(
              ForkJoinAccess::tryForkJoin(pool, numSlots, numOwners, numOwners - 1, countSlot, &c));
          for (size_t i = 0; i < numSlots; ++i) {
            ASSERT_EQ(c.runs[i].load(), 1) << "slot " << i << " of " << numSlots;
          }
          // Pool threads outside the owner set never take part.
          EXPECT_EQ(c.outsiders.load(), 0);
        }
      }
    }
  }
}

TEST(ThreadPool, ForkJoinRejectsUnsupportedJobs) {
  dispenso::ThreadPool pool(4);
  ForkJoinCount c(1024);
  c.pool = &pool;
  EXPECT_FALSE(ForkJoinAccess::tryForkJoin(pool, 1, 1, 0, countSlot, &c));
  EXPECT_FALSE(ForkJoinAccess::tryForkJoin(pool, size_t{1} << 24, 4, 0, countSlot, &c));
  EXPECT_FALSE(ForkJoinAccess::tryForkJoin(pool, 8, 0, 0, countSlot, &c));
  EXPECT_FALSE(ForkJoinAccess::tryForkJoin(pool, 8, 9, 0, countSlot, &c));
  EXPECT_FALSE(ForkJoinAccess::tryForkJoin(pool, 8, 4, 4, countSlot, &c));
  for (auto& r : c.runs) {
    EXPECT_EQ(r.load(), 0);
  }
}

// A job opened from inside another job runs in another job entry while one is free; every
// accepted nested job runs each of its slots exactly once.
TEST(ThreadPool, ForkJoinNestedJobsRunInOtherSlots) {
  dispenso::ThreadPool pool(4);
  struct Ctx {
    dispenso::ThreadPool* pool;
    std::atomic<int> nestedAccepted{0};
    std::atomic<int> nestedSlotsRun{0};
    std::atomic<int> ran{0};
  } ctx{&pool};
  auto run = [](void* p, size_t) {
    auto& c = *static_cast<Ctx*>(p);
    c.ran.fetch_add(1, std::memory_order_relaxed);
    auto count = [](void* q, size_t) {
      static_cast<Ctx*>(q)->nestedSlotsRun.fetch_add(1, std::memory_order_relaxed);
    };
    if (ForkJoinAccess::tryForkJoin(*c.pool, 3, 3, 0, count, &c)) {
      c.nestedAccepted.fetch_add(1, std::memory_order_relaxed);
    }
  };
  for (int rep = 0; rep < 50; ++rep) {
    ctx.ran.store(0);
    ctx.nestedAccepted.store(0);
    ctx.nestedSlotsRun.store(0);
    ASSERT_TRUE(ForkJoinAccess::tryForkJoin(pool, 5, 5, 4, run, &ctx));
    EXPECT_EQ(ctx.ran.load(), 5);
    EXPECT_GE(ctx.nestedAccepted.load(), 1);
    EXPECT_EQ(ctx.nestedSlotsRun.load(), 3 * ctx.nestedAccepted.load());
  }
}

namespace {
struct CountingJob : dispenso::detail::JobDescriptor {
  explicit CountingJob(size_t n) : JobDescriptor{&runSlot}, runs(n) {}
  std::vector<std::atomic<int>> runs;
  std::atomic<size_t> badCount{0};

  static void runSlot(JobDescriptor& d, size_t slot, size_t numSlots) {
    auto& j = static_cast<CountingJob&>(d);
    if (numSlots != j.runs.size()) {
      j.badCount.fetch_add(1, std::memory_order_relaxed);
    }
    j.runs[slot].fetch_add(1, std::memory_order_relaxed);
  }
};
} // namespace

TEST(ThreadPool, ForkJoinTypedDescriptorRunsEverySlotOnce) {
  using dispenso::detail::JobOwnership;
  for (size_t poolSize : {1, 3, 16}) {
    dispenso::ThreadPool pool(poolSize);
    for (JobOwnership ownership : {JobOwnership::kOwned, JobOwnership::kShared}) {
      for (size_t numSlots : {2, 17, 64, 257, 4097}) {
        size_t numOwners = std::min(numSlots, poolSize + 1);
        for (int rep = 0; rep < 10; ++rep) {
          CountingJob job(numSlots);
          ASSERT_TRUE(
              ForkJoinAccess::runJob(pool, job, numSlots, numOwners, numOwners - 1, ownership));
          EXPECT_EQ(job.badCount.load(), 0u);
          for (size_t i = 0; i < numSlots; ++i) {
            ASSERT_EQ(job.runs[i].load(), 1) << "slot " << i << " of " << numSlots;
          }
        }
      }
    }
  }
}

// With every job entry held, another job is refused (the caller dispatches another way); once a
// slot frees, it is accepted again.
TEST(ThreadPool, ForkJoinAllSlotsBusyIsRejected) {
  dispenso::ThreadPool pool(8);
  struct Hold {
    std::atomic<int> started{0};
    std::atomic<bool> release{false};
  } hold;
  auto block = [](void* p, size_t slot) {
    auto& h = *static_cast<Hold*>(p);
    if (slot == 0) {
      h.started.fetch_add(1, std::memory_order_acq_rel);
      while (!h.release.load(std::memory_order_acquire)) {
        std::this_thread::yield();
      }
    }
  };
  // Outside threads each hold a job entry with a job whose caller slot blocks.
  constexpr int kSlots = static_cast<int>(ForkJoinAccess::kJobEntries);
  std::vector<std::thread> holders;
  for (int i = 0; i < kSlots; ++i) {
    holders.emplace_back([&]() { ForkJoinAccess::tryForkJoin(pool, 2, 1, 0, block, &hold); });
  }
  while (hold.started.load(std::memory_order_acquire) < kSlots) {
    std::this_thread::yield();
  }
  std::atomic<int> ran{0};
  auto count = [](void* p, size_t) {
    static_cast<std::atomic<int>*>(p)->fetch_add(1, std::memory_order_relaxed);
  };
  EXPECT_FALSE(ForkJoinAccess::tryForkJoin(pool, 4, 4, 3, count, &ran));
  EXPECT_EQ(ran.load(), 0);
  hold.release.store(true, std::memory_order_release);
  for (auto& t : holders) {
    t.join();
  }
  EXPECT_TRUE(ForkJoinAccess::tryForkJoin(pool, 4, 4, 3, count, &ran));
  EXPECT_EQ(ran.load(), 4);
}

#if defined(__cpp_exceptions)
TEST(ThreadPool, ForkJoinRethrowsAfterAllSlotsRun) {
  dispenso::ThreadPool pool(4);
  struct Ctx {
    std::atomic<int> ran{0};
  } ctx;
  auto run = [](void* p, size_t slot) {
    static_cast<Ctx*>(p)->ran.fetch_add(1, std::memory_order_relaxed);
    if (slot % 3 == 0) {
      throw std::runtime_error("slot failed");
    }
  };
  EXPECT_THROW(ForkJoinAccess::tryForkJoin(pool, 30, 5, 4, run, &ctx), std::runtime_error);
  EXPECT_EQ(ctx.ran.load(), 30);
  // The pool accepts another job after a failed one.
  ctx.ran.store(0);
  auto ok = [](void* p, size_t) { static_cast<Ctx*>(p)->ran.fetch_add(1); };
  EXPECT_TRUE(ForkJoinAccess::tryForkJoin(pool, 30, 5, 4, ok, &ctx));
  EXPECT_EQ(ctx.ran.load(), 30);
}
#endif // __cpp_exceptions

// A slot that blocks (without stealing) on another pool task finishes once a free pool thread runs
// that task. The job has two slots and the pool two threads, so whichever thread blocks in slot 0,
// a pool thread is left to run the task. (With no free thread this would deadlock: a waiting
// caller runs only its own job, see docs/blocking_and_deadlock.md.)
TEST(ThreadPool, ForkJoinSlotBlockedOnPoolTaskRunsOnAFreeThread) {
  dispenso::ThreadPool pool(2);
  struct Ctx {
    dispenso::ThreadPool* pool;
    std::atomic<bool> released{false};
    std::atomic<bool> timedOut{false};
  };
  for (int rep = 0; rep < 200; ++rep) {
    Ctx ctx{&pool};
    auto run = [](void* p, size_t slot) {
      auto& c = *static_cast<Ctx*>(p);
      if (slot != 0) {
        return;
      }
      auto* released = &c.released;
      c.pool->schedule(
          [released]() { released->store(true, std::memory_order_release); },
          dispenso::ForceQueuingTag());
      auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
      while (!c.released.load(std::memory_order_acquire)) {
        if (std::chrono::steady_clock::now() > deadline) {
          c.timedOut.store(true);
          return;
        }
      }
    };
    ASSERT_TRUE(ForkJoinAccess::tryForkJoin(pool, 2, 2, 1, run, &ctx));
    // The releasing task may still be queued if the slot timed out; let it run before ctx goes.
    while (!ctx.released.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    ASSERT_FALSE(ctx.timedOut.load()) << "blocked slot was never released, rep " << rep;
  }
}
