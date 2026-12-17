/*
 * Copyright (c) The dispenso Authors.
 *
 * SPDX-License-Identifier: MIT
 */

// setCpuPriority() and cpuPriority(). Each test runs on a thread of its own, since a level sticks
// to the thread (and on Linux may not be raised again without privilege). The checks read the
// thread's state back from the OS; what a level buys a thread under load is not tested here.

#if defined(_WIN32)
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#include <Windows.h>
#endif // _WIN32

#if defined(__linux__)
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <pthread.h>
#endif // platform

#include <atomic>
#include <chrono>
#include <thread>

#include <dispenso/priority.h>
#include <dispenso/schedulable.h>
#include <dispenso/timed_task.h>

#include <gtest/gtest.h>

using dispenso::CpuPriority;
using dispenso::IoPriority;
using dispenso::PriorityResult;

namespace {
template <typename F>
void onNewThread(F&& f) {
  std::thread(std::forward<F>(f)).join();
}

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
      const PriorityResult r = dispenso::setCpuPriority(level);
      EXPECT_EQ(r.applied, dispenso::cpuPriority().level);
      if (r) {
        EXPECT_EQ(r.applied, level);
        EXPECT_EQ(r.osError, 0);
        EXPECT_FALSE(dispenso::cpuPriority().other);
      } else {
        EXPECT_NE(r.reason, PriorityResult::kOk);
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
    EXPECT_FALSE(state.other);
    const PriorityResult r = dispenso::setCpuPriority(CpuPriority::kNormal);
    EXPECT_TRUE(r || r.reason == PriorityResult::kUnsupported) << r.reason << " " << r.osError;
  });
}

// IoPriority::kLowest and back: neither call fails where kLow itself is supported, and begin/end
// pairs (Windows background mode fails when begun twice) can repeat.
TEST(CpuPriority, IoLowestAndBack) {
  onNewThread([]() {
    for (int i = 0; i < 2; ++i) {
      PriorityResult r = dispenso::setCpuPriority(CpuPriority::kLow, IoPriority::kLowest);
      if (r.reason == PriorityResult::kUnsupported) {
        GTEST_SKIP() << "kLow or kLowest unsupported here";
      }
      EXPECT_TRUE(r) << r.reason << " " << r.osError;
      r = dispenso::setCpuPriority(CpuPriority::kLow, IoPriority::kLowest);
      EXPECT_TRUE(r) << r.reason << " " << r.osError;
      r = dispenso::setCpuPriority(CpuPriority::kLow);
      EXPECT_TRUE(r) << r.reason << " " << r.osError;
    }
  });
}

// A scheduler thread constructed at a level runs its tasks at that level (ImmediateInvoker runs
// them on the scheduler thread; a task already due would run on the caller's, hence the delay).
TEST(CpuPriority, TimedTaskSchedulerRunsAtItsLevel) {
  dispenso::TimedTaskScheduler scheduler(CpuPriority::kLow);
  dispenso::ImmediateInvoker invoker;
  std::atomic<int> seen(-1);
  std::atomic<bool> other(true);
  auto task = scheduler.schedule(
      invoker,
      [&]() {
        const auto state = dispenso::cpuPriority();
        other.store(state.other);
        seen.store(static_cast<int>(state.level));
        return false;
      },
      std::chrono::milliseconds(10));
  while (seen.load() < 0) {
    std::this_thread::yield();
  }
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
  EXPECT_EQ(seen.load(), static_cast<int>(CpuPriority::kLow));
  EXPECT_FALSE(other.load());
#endif // platform
}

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

#if defined(__linux__)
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
    const PriorityResult r = dispenso::setCpuPriority(CpuPriority::kNormal);
    if (r) {
      EXPECT_EQ(threadNice(), 0);
    } else {
      EXPECT_EQ(r.reason, PriorityResult::kNoPermission);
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
    const PriorityResult r = dispenso::setCpuPriority(CpuPriority::kHigh);
    if (r) {
      EXPECT_EQ(threadNice(), -10);
    } else {
      EXPECT_EQ(r.reason, PriorityResult::kNoPermission);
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

TEST(CpuPriority, LinuxIoClass) {
  onNewThread([]() {
    ASSERT_TRUE(dispenso::setCpuPriority(CpuPriority::kNormal, IoPriority::kLowest));
    EXPECT_EQ(threadIoClass(), 3); // idle
    ASSERT_TRUE(dispenso::setCpuPriority(CpuPriority::kNormal));
    EXPECT_EQ(threadIoClass(), 0); // none: derived from the CPU priority again
  });
}

// A nice value set outside dispenso that no level matches reads as the nearest level, flagged.
TEST(CpuPriority, LinuxForeignNiceIsOther) {
  onNewThread([]() {
    ASSERT_EQ(setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 5), 0);
    const auto state = dispenso::cpuPriority();
    EXPECT_EQ(state.level, CpuPriority::kLow);
    EXPECT_TRUE(state.other);
  });
}
#endif // __linux__

#if defined(_WIN32)
TEST(CpuPriority, WindowsLevelsAreThreadOnly) {
  const DWORD processClass = GetPriorityClass(GetCurrentProcess());
  onNewThread([]() {
    ASSERT_TRUE(dispenso::setCpuPriority(CpuPriority::kLow));
    EXPECT_EQ(GetThreadPriority(GetCurrentThread()), THREAD_PRIORITY_BELOW_NORMAL);
    ASSERT_TRUE(dispenso::setCpuPriority(CpuPriority::kHigh));
    EXPECT_EQ(GetThreadPriority(GetCurrentThread()), THREAD_PRIORITY_HIGHEST);
    ASSERT_TRUE(dispenso::setCpuPriority(CpuPriority::kBackground));
    EXPECT_EQ(GetThreadPriority(GetCurrentThread()), THREAD_PRIORITY_IDLE);
    ASSERT_TRUE(dispenso::setCpuPriority(CpuPriority::kNormal));
    EXPECT_EQ(GetThreadPriority(GetCurrentThread()), THREAD_PRIORITY_NORMAL);
  });
  // The process's priority class never moves (the deprecated kHigh changed it).
  EXPECT_EQ(GetPriorityClass(GetCurrentProcess()), processClass);
}
#endif // _WIN32

#if defined(__APPLE__)
TEST(CpuPriority, MacQosClasses) {
  onNewThread([]() {
    ASSERT_TRUE(dispenso::setCpuPriority(CpuPriority::kBackground));
    EXPECT_EQ(qos_class_self(), QOS_CLASS_BACKGROUND);
    ASSERT_TRUE(dispenso::setCpuPriority(CpuPriority::kLow));
    EXPECT_EQ(qos_class_self(), QOS_CLASS_UTILITY);
    ASSERT_TRUE(dispenso::setCpuPriority(CpuPriority::kHigh));
    EXPECT_EQ(qos_class_self(), QOS_CLASS_USER_INTERACTIVE);
    ASSERT_TRUE(dispenso::setCpuPriority(CpuPriority::kNormal));
    EXPECT_EQ(qos_class_self(), QOS_CLASS_DEFAULT);
  });
}
#endif // __APPLE__

#if defined(__FreeBSD__)
TEST(CpuPriority, FreeBsdLowAndHighUnsupported) {
  onNewThread([]() {
    EXPECT_EQ(dispenso::setCpuPriority(CpuPriority::kLow).reason, PriorityResult::kUnsupported);
    EXPECT_EQ(dispenso::setCpuPriority(CpuPriority::kHigh).reason, PriorityResult::kUnsupported);
    EXPECT_TRUE(dispenso::setCpuPriority(CpuPriority::kNormal));
  });
}
#endif // __FreeBSD__
