/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include <dispenso/distributed_rw_lock.h>

#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

// ---------------------------------------------------------------------------
// DistributedRWLock (public wrapper with cached TLS slot)
// ---------------------------------------------------------------------------

TEST(DistributedRWLock, UncontestedReadWrite) {
  dispenso::DistributedRWLock<> mtx;
  int value = 0;

  {
    std::unique_lock<dispenso::DistributedRWLock<>> lk(mtx);
    value = 42;
  }

  {
    std::shared_lock<dispenso::DistributedRWLock<>> lk(mtx);
    EXPECT_EQ(value, 42);
  }
}

TEST(DistributedRWLock, MultipleReaders) {
  dispenso::DistributedRWLock<> mtx;
  const int sharedData = 123;
  std::atomic<int> readCount{0};
  constexpr int kNumThreads = 8;
  constexpr int kReadsPerThread = 10000;

  std::vector<std::thread> readers;
  for (int t = 0; t < kNumThreads; ++t) {
    readers.emplace_back([&]() {
      for (int i = 0; i < kReadsPerThread; ++i) {
        std::shared_lock<dispenso::DistributedRWLock<>> lk(mtx);
        EXPECT_EQ(sharedData, 123);
        readCount.fetch_add(1, std::memory_order_relaxed);
      }
    });
  }

  for (auto& t : readers) {
    t.join();
  }

  EXPECT_EQ(readCount.load(), kNumThreads * kReadsPerThread);
}

TEST(DistributedRWLock, WriterExclusion) {
  dispenso::DistributedRWLock<> mtx;
  int count = 0;
  constexpr int kPerThreadTotal = 50000;

  auto writerFn = [&]() {
    for (int i = 0; i < kPerThreadTotal; ++i) {
      std::unique_lock<dispenso::DistributedRWLock<>> lk(mtx);
      ++count;
    }
  };

  std::thread t0(writerFn);
  std::thread t1(writerFn);
  t0.join();
  t1.join();

  EXPECT_EQ(count, 2 * kPerThreadTotal);
}

TEST(DistributedRWLock, ReaderWriterContention) {
  dispenso::DistributedRWLock<> mtx;
  int guardedCount = 0;
  constexpr int kWriterTotal = 10000;
  constexpr int kReaderTotal = 100000;

  auto writerFn = [&]() {
    for (int i = 0; i < kWriterTotal; ++i) {
      std::unique_lock<dispenso::DistributedRWLock<>> lk(mtx);
      ++guardedCount;
    }
  };

  auto readerFn = [&]() {
    for (int i = 0; i < kReaderTotal; ++i) {
      std::shared_lock<dispenso::DistributedRWLock<>> lk(mtx);
      // Under the shared lock the writer cannot be mid-update, so each read
      // observes a committed value in [0, kWriterTotal]; a torn read from a
      // broken lock would fall outside that range.
      int val = guardedCount;
      EXPECT_GE(val, 0);
      EXPECT_LE(val, kWriterTotal);
    }
  };

  std::thread writer(writerFn);
  std::thread reader(readerFn);
  writer.join();
  reader.join();

  EXPECT_EQ(guardedCount, kWriterTotal);
}

TEST(DistributedRWLock, TryLockShared) {
  dispenso::DistributedRWLock<> mtx;

  // Should succeed when no writer holds the lock
  EXPECT_TRUE(mtx.try_lock_shared());
  mtx.unlock_shared();

  // Should fail when writer holds the lock
  mtx.lock();
  // try_lock_shared from the same thread while holding write lock
  // is UB for most mutexes, but we can test try_lock from another thread
  std::atomic<bool> gotLock{false};
  std::thread t([&]() { gotLock.store(mtx.try_lock_shared()); });
  t.join();
  EXPECT_FALSE(gotLock.load());
  mtx.unlock();
}

TEST(DistributedRWLock, TryLock) {
  dispenso::DistributedRWLock<> mtx;

  // Should succeed when unlocked
  EXPECT_TRUE(mtx.try_lock());
  mtx.unlock();

  // Should fail when another writer holds it
  mtx.lock();
  std::atomic<bool> gotLock{false};
  std::thread t([&]() { gotLock.store(mtx.try_lock()); });
  t.join();
  EXPECT_FALSE(gotLock.load());
  mtx.unlock();

  // The failed try_lock must have rolled back its partial writer-bit acquisition
  // cleanly — the lock should still be acquirable.
  EXPECT_TRUE(mtx.try_lock());
  mtx.unlock();
}

TEST(DistributedRWLock, Alignment) {
  static_assert(
      alignof(dispenso::DistributedRWLock<>) >= dispenso::kCacheLineSize,
      "DistributedRWLock must be cache-line aligned");
}

TEST(DistributedRWLock, SharedLockCompat) {
  // Verify std::shared_lock<DistributedRWLock> compiles and works
  dispenso::DistributedRWLock<> mtx;
  std::shared_lock<dispenso::DistributedRWLock<>> lk(mtx);
  lk.unlock();
  lk.lock();
}

TEST(DistributedRWLock, UniqueLockCompat) {
  // Verify std::unique_lock<DistributedRWLock> compiles and works
  dispenso::DistributedRWLock<> mtx;
  std::unique_lock<dispenso::DistributedRWLock<>> lk(mtx);
  lk.unlock();
  lk.lock();
}

// ---------------------------------------------------------------------------
// Stress tests — exercise contention paths at scale
// ---------------------------------------------------------------------------

// Stress the DistributedRWLock public wrapper under high thread count to
// exercise the TLS slot caching and ensure no slot collisions cause correctness
// issues.
TEST(DistributedRWLock, StressHighThreadCount) {
  dispenso::DistributedRWLock<16> mtx;
  int64_t guardedValue = 0;

  constexpr int kNumWriters = 4;
  constexpr int kNumReaders = 28;
  constexpr int kWriteIters = 10000;
  constexpr int kReadIters = 50000;

  std::vector<std::thread> threads;

  for (int w = 0; w < kNumWriters; ++w) {
    threads.emplace_back([&]() {
      for (int i = 0; i < kWriteIters; ++i) {
        std::unique_lock<dispenso::DistributedRWLock<16>> lk(mtx);
        ++guardedValue;
      }
    });
  }

  for (int r = 0; r < kNumReaders; ++r) {
    threads.emplace_back([&]() {
      for (int i = 0; i < kReadIters; ++i) {
        std::shared_lock<dispenso::DistributedRWLock<16>> lk(mtx);
        // Each read observes a committed value in [0, kNumWriters*kWriteIters].
        int64_t val = guardedValue;
        EXPECT_GE(val, 0);
        EXPECT_LE(val, static_cast<int64_t>(kNumWriters) * kWriteIters);
      }
    });
  }

  for (auto& t : threads) {
    t.join();
  }

  EXPECT_EQ(guardedValue, static_cast<int64_t>(kNumWriters) * kWriteIters);
}
