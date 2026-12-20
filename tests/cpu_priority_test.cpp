/*
 * Copyright (c) The dispenso Authors.
 *
 * SPDX-License-Identifier: MIT
 */

// setCpuPriority() and cpuPriority(). Each test runs on a thread of its own, since a level sticks
// to the thread (and on Linux may not be raised again without privilege). The checks read the
// thread's state back from the OS; what a level buys a thread under load is not tested here.

#include <atomic>
#include <chrono>
#include <thread>

#include <dispenso/priority.h>
#include <dispenso/schedulable.h>
#include <dispenso/timed_task.h>

#include <gtest/gtest.h>

#include "cpu_priority_test_util.h"

using dispenso::CpuPriority;
using dispenso::CpuPriorityResult;
using dispenso::CpuPriorityState;
using dispenso::IoPriority;
using dispenso::IoPriorityResult;
using dispenso::PriorityStatus;

namespace {
const CpuPriority kLevels[] = {
    CpuPriority::kBackground,
    CpuPriority::kLow,
    CpuPriority::kNormal,
    CpuPriority::kHigh};
} // namespace

// Whatever happens, the result agrees with what the thread reads back, and a level that was
// applied is the level asked for.
TEST(CpuPriority, ResultMatchesWhatTheThreadReads) {
  for (CpuPriority level : kLevels) {
    onNewThread([level]() {
      const CpuPriorityResult r = dispenso::setCpuPriority(level);
      EXPECT_EQ(r.applied, dispenso::cpuPriority().level);
      EXPECT_EQ(r.match, dispenso::cpuPriority().match);
      if (r) {
        EXPECT_EQ(r.match, CpuPriorityState::kExact);
        EXPECT_EQ(r.applied, level);
        EXPECT_EQ(r.osError, 0);
        EXPECT_EQ(dispenso::cpuPriority().match, CpuPriorityState::kExact);
      } else {
        EXPECT_NE(r.status, PriorityStatus::kOk);
      }
    });
  }
}

// A new thread is at kNormal, and asking for kNormal again succeeds wherever the platform
// supports levels at all.
TEST(CpuPriority, NewThreadIsNormal) {
  onNewThread([]() {
    const auto state = dispenso::cpuPriority();
    EXPECT_EQ(state.level, CpuPriority::kNormal);
    EXPECT_NE(state.match, CpuPriorityState::kNearest);
    const CpuPriorityResult r = dispenso::setCpuPriority(CpuPriority::kNormal);
    EXPECT_TRUE(r || r.status == PriorityStatus::kUnsupported)
        << static_cast<int>(r.status) << " " << r.osError;
  });
}

// IoPriority::kLowest and back, twice over, with repeats (Windows background mode fails when
// begun or ended twice), and the CPU level untouched throughout.
TEST(CpuPriority, IoLowestAndBack) {
  onNewThread([]() {
    for (int i = 0; i < 2; ++i) {
      IoPriorityResult r = dispenso::setIoPriority(IoPriority::kLowest);
      if (r.status == PriorityStatus::kUnsupported) {
        EXPECT_EQ(r.applied, IoPriority::kDefault);
        GTEST_SKIP() << "IoPriority::kLowest unsupported here";
      }
      EXPECT_TRUE(r) << static_cast<int>(r.status) << " " << r.osError;
      EXPECT_EQ(r.applied, IoPriority::kLowest);
      r = dispenso::setIoPriority(IoPriority::kLowest);
      EXPECT_TRUE(r) << static_cast<int>(r.status) << " " << r.osError;
#if !defined(_WIN32)
      // (Background mode lowers the CPU priority on Windows.)
      EXPECT_EQ(dispenso::cpuPriority().level, CpuPriority::kNormal);
#endif // !_WIN32
      r = dispenso::setIoPriority(IoPriority::kDefault);
      EXPECT_TRUE(r) << static_cast<int>(r.status) << " " << r.osError;
      EXPECT_EQ(r.applied, IoPriority::kDefault);
      r = dispenso::setIoPriority(IoPriority::kDefault);
      EXPECT_TRUE(r) << static_cast<int>(r.status) << " " << r.osError;
    }
  });
}

#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
namespace {
// The level a task scheduled on the scheduler's own thread sees (ImmediateInvoker runs it there; a
// task already due would run on the caller's, hence the delay), as an int; -1 when the level read
// back is not exact.
int levelOnSchedulerThread(dispenso::TimedTaskScheduler& scheduler) {
  dispenso::ImmediateInvoker invoker;
  std::atomic<int> seen(-2);
  auto task = scheduler.schedule(
      invoker,
      [&]() {
        const auto state = dispenso::cpuPriority();
        seen.store(state.match == CpuPriorityState::kExact ? static_cast<int>(state.level) : -1);
        return false;
      },
      std::chrono::milliseconds(10));
  while (seen.load() == -2) {
    std::this_thread::yield();
  }
  return seen.load();
}
} // namespace

// A scheduler thread constructed at a level runs its tasks at that level.
TEST(CpuPriority, TimedTaskSchedulerRunsAtItsLevel) {
  dispenso::TimedTaskScheduler scheduler(CpuPriority::kLow);
  EXPECT_EQ(levelOnSchedulerThread(scheduler), static_cast<int>(CpuPriority::kLow));
}

// Explicit kNormal means what it means in setCpuPriority(): normal, without the default
// constructor's raise (which on Windows and macOS reads as kHigh).
TEST(CpuPriority, TimedTaskSchedulerExplicitNormal) {
  dispenso::TimedTaskScheduler scheduler(CpuPriority::kNormal);
  EXPECT_EQ(levelOnSchedulerThread(scheduler), static_cast<int>(CpuPriority::kNormal));
}

// setPriority() takes effect before the next task is dispatched.
TEST(CpuPriority, TimedTaskSchedulerSetPriority) {
  dispenso::TimedTaskScheduler scheduler;
  scheduler.setPriority(CpuPriority::kLow);
  EXPECT_EQ(levelOnSchedulerThread(scheduler), static_cast<int>(CpuPriority::kLow));
}
#endif // platform

// The default scheduler's thread keeps running tasks; its level is the platform's "a little above
// normal" (see TimedTaskScheduler()), so only that it runs is checked.
TEST(CpuPriority, DefaultTimedTaskSchedulerRuns) {
  dispenso::TimedTaskScheduler scheduler;
  dispenso::ImmediateInvoker invoker;
  std::atomic<bool> ran(false);
  auto task = scheduler.schedule(
      invoker,
      [&]() {
        ran.store(true);
        return false;
      },
      std::chrono::milliseconds(10));
  while (!ran.load()) {
    std::this_thread::yield();
  }
}
