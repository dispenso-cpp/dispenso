/*
 * Copyright (c) The dispenso Authors.
 *
 * SPDX-License-Identifier: MIT
 */

// Linux checks of setCpuPriority() and cpuPriority(); the portable ones are in
// cpu_priority_test.cpp.

#if defined(__linux__)
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <dispenso/priority.h>

#include <gtest/gtest.h>

#include "cpu_priority_test_util.h"

using dispenso::CpuPriority;
using dispenso::CpuPriorityResult;
using dispenso::CpuPriorityState;
using dispenso::IoPriority;
using dispenso::PriorityStatus;

namespace {
int threadNice() {
  return getpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)));
}

int threadPolicy() {
  int policy;
  struct sched_param param;
  EXPECT_EQ(pthread_getschedparam(pthread_self(), &policy, &param), 0);
  return policy;
}

// The kernel's policy for the thread, read and set with the system calls: musl's
// sched_getscheduler() and sched_setscheduler() always fail.
int kernelPolicy() {
  return static_cast<int>(syscall(SYS_sched_getscheduler, 0));
}

int setKernelPolicy(int policy, int priority) {
  struct sched_param param;
  param.sched_priority = priority;
  return static_cast<int>(syscall(SYS_sched_setscheduler, 0, policy, &param));
}

int threadIoClass() {
  const long v = syscall(SYS_ioprio_get, 1, static_cast<int>(syscall(SYS_gettid)));
  return v < 0 ? -1 : static_cast<int>(v >> 13);
}
} // namespace

TEST(CpuPriority, LinuxLevels) {
  onNewThread([]() {
    ASSERT_TRUE(dispenso::setCpuPriority(CpuPriority::kLow));
    EXPECT_EQ(threadPolicy(), SCHED_OTHER);
    EXPECT_EQ(threadNice(), 10);
    // Back up needs privilege; without it the thread keeps kLow and says why.
    const CpuPriorityResult r = dispenso::setCpuPriority(CpuPriority::kNormal);
    if (r) {
      EXPECT_EQ(threadNice(), 0);
    } else {
      EXPECT_EQ(r.status, PriorityStatus::kNoPermission);
      EXPECT_EQ(r.applied, CpuPriority::kLow);
      EXPECT_EQ(threadNice(), 10);
    }
  });
  onNewThread([]() {
    ASSERT_TRUE(dispenso::setCpuPriority(CpuPriority::kBackground));
    EXPECT_EQ(threadPolicy(), SCHED_IDLE);
    EXPECT_EQ(dispenso::cpuPriority().level, CpuPriority::kBackground);
  });
  onNewThread([]() {
    const CpuPriorityResult r = dispenso::setCpuPriority(CpuPriority::kHigh);
    if (r) {
      EXPECT_EQ(threadNice(), -10);
    } else {
      EXPECT_EQ(r.status, PriorityStatus::kNoPermission);
      EXPECT_EQ(r.applied, CpuPriority::kNormal);
      EXPECT_EQ(threadNice(), 0);
    }
  });
}

// Only the calling thread changes: another thread keeps nice 0.
TEST(CpuPriority, LinuxOnlyTheCallingThread) {
  std::atomic<int> stage(0);
  std::atomic<int> otherNice(99);
  std::thread other([&]() {
    while (stage.load() < 1) {
      std::this_thread::yield();
    }
    otherNice.store(threadNice());
    stage.store(2);
  });
  onNewThread([&]() {
    ASSERT_TRUE(dispenso::setCpuPriority(CpuPriority::kLow));
    stage.store(1);
    while (stage.load() < 2) {
      std::this_thread::yield();
    }
  });
  other.join();
  EXPECT_EQ(otherNice.load(), 0);
}

// The I/O class follows setIoPriority() only: a CPU change leaves it alone.
TEST(CpuPriority, LinuxIoClass) {
  onNewThread([]() {
    ASSERT_TRUE(dispenso::setIoPriority(IoPriority::kLowest));
    EXPECT_EQ(threadIoClass(), 3); // idle
    ASSERT_TRUE(dispenso::setCpuPriority(CpuPriority::kLow));
    EXPECT_EQ(threadIoClass(), 3);
    ASSERT_TRUE(dispenso::setIoPriority(IoPriority::kDefault));
    EXPECT_EQ(threadIoClass(), 0); // none: derived from the CPU priority again
  });
}

// A policy set outside dispenso (with sched_setscheduler(), which glibc's pthread cache does not
// see) is read from the kernel, and a refused request leaves it in place.
TEST(CpuPriority, LinuxExternalBatchPolicy) {
  onNewThread([]() {
    struct sched_param param;
    param.sched_priority = 0;
    // Warm glibc's cache of the policy first, as an earlier pthread call would.
    int policy;
    ASSERT_EQ(pthread_getschedparam(pthread_self(), &policy, &param), 0);
    ASSERT_EQ(setKernelPolicy(SCHED_BATCH, 0), 0);
    const auto state = dispenso::cpuPriority();
    EXPECT_EQ(state.level, CpuPriority::kLow);
    EXPECT_EQ(state.match, CpuPriorityState::kNearest);

    const CpuPriorityResult high = dispenso::setCpuPriority(CpuPriority::kHigh);
    if (!high) {
      // Without privilege: the thread keeps SCHED_BATCH.
      EXPECT_EQ(high.status, PriorityStatus::kNoPermission);
      EXPECT_EQ(kernelPolicy(), SCHED_BATCH);
      ASSERT_TRUE(dispenso::setCpuPriority(CpuPriority::kNormal));
    }
    EXPECT_EQ(kernelPolicy(), SCHED_OTHER);
  });
}

// A real-time thread is left alone. Needs privilege to set up; skipped without it.
TEST(CpuPriority, LinuxRealtimeIsRefused) {
  onNewThread([]() {
    if (setKernelPolicy(SCHED_RR, 1) != 0) {
      GTEST_SKIP() << "no privilege for SCHED_RR";
    }
    const CpuPriorityResult r = dispenso::setCpuPriority(CpuPriority::kLow);
    EXPECT_EQ(r.status, PriorityStatus::kRealtimePolicy);
    EXPECT_EQ(r.applied, CpuPriority::kHigh);
    EXPECT_EQ(r.match, CpuPriorityState::kNearest);
    EXPECT_EQ(kernelPolicy(), SCHED_RR);
    EXPECT_EQ(dispenso::cpuPriority().match, CpuPriorityState::kNearest);
  });
}

// A nice value set outside dispenso that no level matches reads as the nearest level, flagged.
TEST(CpuPriority, LinuxForeignNiceIsOther) {
  onNewThread([]() {
    ASSERT_EQ(setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 5), 0);
    const auto state = dispenso::cpuPriority();
    EXPECT_EQ(state.level, CpuPriority::kLow);
    EXPECT_EQ(state.match, CpuPriorityState::kNearest);
  });
}
#endif // __linux__
