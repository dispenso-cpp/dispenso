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
#include <mach/mach.h>
#include <mach/thread_policy.h>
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
using dispenso::CpuPriorityResult;
using dispenso::CpuPriorityState;
using dispenso::IoPriority;
using dispenso::IoPriorityResult;
using dispenso::PriorityStatus;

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
    // A thread-scoped disk policy would take the thread out of QoS, so it is not offered.
    EXPECT_EQ(dispenso::setIoPriority(IoPriority::kLowest).status, PriorityStatus::kUnsupported);
    ASSERT_TRUE(dispenso::setCpuPriority(CpuPriority::kLow));
    EXPECT_EQ(qos_class_self(), QOS_CLASS_UTILITY);
  });
}

// A thread under the time-constraint policy (as real-time audio sets it) is left alone, and reads
// as the nearest level, kHigh.
TEST(CpuPriority, MacTimeConstraintIsRefused) {
  onNewThread([]() {
    const mach_port_t self = pthread_mach_thread_np(pthread_self());
    mach_timebase_info_data_t info;
    mach_timebase_info(&info);
    const double msToAbs = static_cast<double>(info.denom) / info.numer * 1e6;
    thread_time_constraint_policy_data_t policy;
    policy.period = 0;
    policy.computation = static_cast<uint32_t>(1.0 * msToAbs);
    policy.constraint = static_cast<uint32_t>(10.0 * msToAbs);
    policy.preemptible = 1;
    if (thread_policy_set(
            self,
            THREAD_TIME_CONSTRAINT_POLICY,
            reinterpret_cast<thread_policy_t>(&policy),
            THREAD_TIME_CONSTRAINT_POLICY_COUNT) != KERN_SUCCESS) {
      GTEST_SKIP() << "time-constraint policy refused";
    }
    const CpuPriorityResult r = dispenso::setCpuPriority(CpuPriority::kLow);
    EXPECT_EQ(r.status, PriorityStatus::kRealtimePolicy);
    EXPECT_EQ(r.applied, CpuPriority::kHigh);
    EXPECT_EQ(r.match, CpuPriorityState::kNearest);
    const auto state = dispenso::cpuPriority();
    EXPECT_EQ(state.level, CpuPriority::kHigh);
    EXPECT_EQ(state.match, CpuPriorityState::kNearest);
    // Still under the policy.
    thread_time_constraint_policy_data_t now;
    mach_msg_type_number_t count = THREAD_TIME_CONSTRAINT_POLICY_COUNT;
    boolean_t isDefault = FALSE; // in: FALSE asks for the thread's policy, not the default
    ASSERT_EQ(
        thread_policy_get(
            self,
            THREAD_TIME_CONSTRAINT_POLICY,
            reinterpret_cast<thread_policy_t>(&now),
            &count,
            &isDefault),
        KERN_SUCCESS);
    EXPECT_FALSE(isDefault);
  });
}
#endif // __APPLE__

#if defined(__FreeBSD__)
TEST(CpuPriority, FreeBsdLowAndHighUnsupported) {
  onNewThread([]() {
    EXPECT_EQ(dispenso::setCpuPriority(CpuPriority::kLow).status, PriorityStatus::kUnsupported);
    EXPECT_EQ(dispenso::setCpuPriority(CpuPriority::kHigh).status, PriorityStatus::kUnsupported);
    EXPECT_TRUE(dispenso::setCpuPriority(CpuPriority::kNormal));
  });
}
#endif // __FreeBSD__
