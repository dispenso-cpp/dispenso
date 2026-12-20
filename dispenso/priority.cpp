/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include <dispenso/detail/priority_impl.h>
#include <dispenso/detail/thread_state.h>
#include <dispenso/priority.h>

#if (defined(__unix__) || defined(unix)) && !defined(USG)
#include <sys/param.h>
#endif

#if defined(__linux__)
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#elif defined(__APPLE__)
#include <errno.h>
#include <mach/mach_time.h>
#include <mach/thread_act.h>
#include <mach/thread_policy.h>
#include <pthread.h>
#include <sys/qos.h>
#include <sys/resource.h>
#elif defined(_WIN32)
#include <Windows.h>
#elif defined(BSD)
#include <errno.h>
#include <sys/rtprio.h>
#include <sys/types.h>
#endif

namespace dispenso {

namespace {
ThreadPriority& legacyPriority() {
  return detail::threadState().legacyPriority;
}
} // namespace

ThreadPriority getCurrentThreadPriority() {
  return legacyPriority();
}

bool setCurrentThreadPriority(ThreadPriority prio) {
  return detail::setThreadPriority(prio);
}

#ifdef __APPLE__
namespace {
// Whether the thread is under the time-constraint (real-time) policy. False if it cannot tell.
bool underTimeConstraintPolicy(mach_port_t threadport) {
  thread_time_constraint_policy_data_t current;
  mach_msg_type_number_t count = THREAD_TIME_CONSTRAINT_POLICY_COUNT;
  boolean_t isDefault = FALSE;
  return thread_policy_get(
             threadport,
             THREAD_TIME_CONSTRAINT_POLICY,
             (thread_policy_t)&current,
             &count,
             &isDefault) == KERN_SUCCESS &&
      !isDefault;
}

// Returns a thread that kRealtime put under the time-constraint policy to the standard policy.
bool leaveTimeConstraintPolicy(mach_port_t threadport) {
  if (!underTimeConstraintPolicy(threadport)) {
    return true;
  }
  thread_standard_policy_data_t standard = {};
  return thread_policy_set(
             threadport,
             THREAD_STANDARD_POLICY,
             (thread_policy_t)&standard,
             THREAD_STANDARD_POLICY_COUNT) == KERN_SUCCESS;
}
} // namespace

bool detail::setThreadPriority(ThreadPriority prio) {
  mach_port_t threadport = pthread_mach_thread_np(pthread_self());
  if (prio == ThreadPriority::kRealtime) {
    mach_timebase_info_data_t info;
    mach_timebase_info(&info);
    double msToAbsTime = ((double)info.denom / (double)info.numer) * 1000000.0;
    thread_time_constraint_policy_data_t time_constraints;
    time_constraints.period = 0;
    time_constraints.computation = static_cast<uint32_t>(1.0 * msToAbsTime);
    time_constraints.constraint = static_cast<uint32_t>(10.0 * msToAbsTime);
    time_constraints.preemptible = 0;

    if (thread_policy_set(
            threadport,
            THREAD_TIME_CONSTRAINT_POLICY,
            (thread_policy_t)&time_constraints,
            THREAD_TIME_CONSTRAINT_POLICY_COUNT) != KERN_SUCCESS) {
      return false;
    }
  } else if (!leaveTimeConstraintPolicy(threadport)) {
    return false;
  }

  // https://fergofrog.com/code/cbowser/xnu/osfmk/kern/sched.h.html#_M/MAXPRI_USER
  struct thread_precedence_policy ttcpolicy;

  switch (prio) {
    case ThreadPriority::kLow:
      ttcpolicy.importance = 20;
      break;
    case ThreadPriority::kNormal:
      ttcpolicy.importance = 37;
      break;
    case ThreadPriority::kHigh: // fallthrough
    case ThreadPriority::kRealtime:
      ttcpolicy.importance = 63;
      break;
  }

  if (thread_policy_set(
          threadport,
          THREAD_PRECEDENCE_POLICY,
          (thread_policy_t)&ttcpolicy,
          THREAD_PRECEDENCE_POLICY_COUNT) != KERN_SUCCESS) {
    return false;
  }

  legacyPriority() = prio;
  return true;
}
#elif defined(_WIN32)
// https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-setthreadpriority
bool detail::setThreadPriority(ThreadPriority prio) {
  if (prio == ThreadPriority::kRealtime) {
    HANDLE process = GetCurrentProcess();
    DWORD previous = GetPriorityClass(process);
    if (!SetPriorityClass(process, REALTIME_PRIORITY_CLASS)) {
      return false;
    }
    if (GetPriorityClass(process) != REALTIME_PRIORITY_CLASS) {
      // Without SeIncreaseBasePriorityPrivilege (an elevated process) Windows grants the high
      // class instead and still reports success. Put the class back: kRealtime was not applied.
      if (previous) {
        SetPriorityClass(process, previous);
      }
      return false;
    }
  }

  if (prio == ThreadPriority::kHigh) {
    // Best effort
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
  }

  bool success = false;
  switch (prio) {
    case ThreadPriority::kLow:
      success = SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
      break;
    case ThreadPriority::kNormal:
      success = SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
      break;
    case ThreadPriority::kHigh: // fallthrough
    case ThreadPriority::kRealtime:
      success = SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
      break;
  }

  if (!success) {
    return false;
  }

  legacyPriority() = prio;
  return true;
}
#elif defined(__linux__)
namespace {
// Returns a thread that kRealtime put under SCHED_FIFO (or one under SCHED_RR) to SCHED_OTHER.
// Moving to a non-real-time policy needs no privilege; the thread keeps its nice value.
bool leaveRealtimePolicy() {
  int policy;
  struct sched_param param;
  if (pthread_getschedparam(pthread_self(), &policy, &param)) {
    return false;
  }
  if (policy != SCHED_FIFO && policy != SCHED_RR) {
    return true;
  }
  param.sched_priority = 0;
  return pthread_setschedparam(pthread_self(), SCHED_OTHER, &param) == 0;
}

// Sets the calling thread's nice value. On Linux the nice value is the thread's own (see
// pthreads(7)), and setpriority() on the thread's id sets it outright, where nice() adds to it.
bool setThreadNice(int value) {
  return setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), value) == 0;
}

// kHigh: nice -20 for a thread with CAP_SYS_NICE; otherwise as low as RLIMIT_NICE allows (to 20
// minus its soft limit, which is raised to the hard limit), and nothing where that is not below 0.
bool setHighNice() {
  if (setThreadNice(-20)) {
    return true;
  }
  struct rlimit rlim;
  if (getrlimit(RLIMIT_NICE, &rlim)) {
    return false;
  }
  const rlim_t ceiling = std::min<rlim_t>(rlim.rlim_max, 40);
  if (ceiling <= 20) {
    return false;
  }
  if (rlim.rlim_cur < ceiling) {
    rlim.rlim_cur = rlim.rlim_max;
    (void)setrlimit(RLIMIT_NICE, &rlim);
  }
  return setThreadNice(20 - static_cast<int>(ceiling));
}
} // namespace

bool detail::setThreadPriority(ThreadPriority prio) {
  if (prio == ThreadPriority::kRealtime) {
    struct sched_param param;
    param.sched_priority = 99;
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &param)) {
      return false;
    }
    // The nice value does not apply under SCHED_FIFO.
    legacyPriority() = prio;
    return true;
  }

  if (!leaveRealtimePolicy()) {
    return false;
  }

  bool success = false;
  switch (prio) {
    case ThreadPriority::kLow:
      success = setThreadNice(10);
      break;
    case ThreadPriority::kNormal:
      success = setThreadNice(0);
      break;
    case ThreadPriority::kHigh:
      success = setHighNice();
      break;
    case ThreadPriority::kRealtime:
      break;
  }
  if (!success) {
    return false;
  }
  legacyPriority() = prio;
  return true;
}
#elif defined(__FreeBSD__)
// Tested on FreeBSD 15.1. kLow/kNormal/kHigh all use RTP_PRIO_NORMAL (recomputed
// by ULE), so only kRealtime is meaningfully differentiated. IDLE/REALTIME would
// separate them but require privilege and IDLE starves under load, so keep NORMAL.
bool detail::setThreadPriority(ThreadPriority prio) {
  struct rtprio rtp;

  if (prio == ThreadPriority::kRealtime) {
    rtp.type = RTP_PRIO_REALTIME;
    rtp.prio = 10;
    if (rtprio_thread(RTP_SET, 0, &rtp)) {
      return false;
    }
  } else {
    rtp.type = RTP_PRIO_NORMAL;
    switch (prio) {
      case ThreadPriority::kLow:
        rtp.prio = 31;
        break;
      case ThreadPriority::kNormal:
        rtp.prio = 15;
        break;
      case ThreadPriority::kHigh: // fallthrough
      case ThreadPriority::kRealtime:
        rtp.prio = 0;
        break;
    }
    if (rtprio_thread(RTP_SET, 0, &rtp)) {
      return false;
    }
  }
  legacyPriority() = prio;
  return true;
}
#else
bool detail::setThreadPriority(ThreadPriority prio) {
  (void)prio;
  return false;
}

#endif // platform

// setCpuPriority(), setIoPriority() and cpuPriority(): per-thread on every platform (see
// priority.h for the table).
namespace {
CpuPriorityResult okResult(CpuPriority level) {
  return CpuPriorityResult{level, CpuPriorityState::kExact, PriorityStatus::kOk, 0};
}

CpuPriorityResult refused(PriorityStatus reason, int osError) {
  const CpuPriorityState now = cpuPriority();
  return CpuPriorityResult{now.level, now.match, reason, osError};
}

#if defined(__linux__) || defined(_WIN32)
// Whether setIoPriority() put this thread's I/O in the lowest class, so that the result can say
// what the thread has (and, on Windows, so that background mode is not begun or ended twice).
DISPENSO_THREAD_LOCAL bool g_ioLowered = false;

IoPriority currentIo() {
  return g_ioLowered ? IoPriority::kLowest : IoPriority::kDefault;
}
#endif // __linux__ || _WIN32
} // namespace

#if defined(__linux__)
namespace {
// ioprio_set has no glibc wrapper; these are the kernel's values (linux/ioprio.h).
constexpr int kIoprioWhoProcess = 1; // a thread id, despite the name
constexpr int kIoprioClassShift = 13;
constexpr int kIoprioClassNone = 0;
constexpr int kIoprioClassIdle = 3;

id_t currentTid() {
  return static_cast<id_t>(syscall(SYS_gettid));
}

PriorityStatus reasonFor(int err) {
  return err == EPERM || err == EACCES ? PriorityStatus::kNoPermission : PriorityStatus::kFailed;
}

// The thread's policy as the kernel has it. pthread_getschedparam() may answer from glibc's cache,
// which a change made with sched_setscheduler() (or by another process) does not update. The
// system call directly: musl's sched_getscheduler() always fails (ENOSYS), since Linux's
// per-thread meaning conflicts with POSIX's per-process one.
int currentPolicy() {
  const int policy = static_cast<int>(syscall(SYS_sched_getscheduler, 0));
  if (policy < 0) {
    return SCHED_OTHER;
  }
#if defined(SCHED_RESET_ON_FORK)
  return policy & ~SCHED_RESET_ON_FORK;
#else
  return policy;
#endif // SCHED_RESET_ON_FORK
}

bool isRealtimePolicy(int policy) {
  return policy != SCHED_OTHER && policy != SCHED_BATCH && policy != SCHED_IDLE;
}

// Puts the thread under a non-real-time policy (SCHED_OTHER, SCHED_BATCH or SCHED_IDLE); returns 0
// or the error. Through pthread_setschedparam() so that glibc's cache stays right.
int setPolicy(int policy) {
  struct sched_param param;
  param.sched_priority = 0;
  return pthread_setschedparam(pthread_self(), policy, &param);
}
} // namespace

CpuPriorityResult setCpuPriority(CpuPriority level) {
  const int oldPolicy = currentPolicy();
  if (isRealtimePolicy(oldPolicy)) {
    // Set outside dispenso (or by the deprecated kRealtime); leaving it is the caller's decision.
    return refused(PriorityStatus::kRealtimePolicy, 0);
  }
  errno = 0;
  const int oldNice = getpriority(PRIO_PROCESS, currentTid());
  if (level == CpuPriority::kBackground) {
    if (oldPolicy != SCHED_IDLE) {
      if (int err = setPolicy(SCHED_IDLE)) {
        return refused(reasonFor(err), err);
      }
    }
    return okResult(level);
  }
  // Out of SCHED_IDLE or SCHED_BATCH to normal scheduling first.
  if (oldPolicy != SCHED_OTHER) {
    if (int err = setPolicy(SCHED_OTHER)) {
      return refused(reasonFor(err), err);
    }
  }
  const int nice = level == CpuPriority::kLow ? 10 : level == CpuPriority::kNormal ? 0 : -10;
  if (nice != oldNice && setpriority(PRIO_PROCESS, currentTid(), nice) != 0) {
    const int err = errno;
    if (oldPolicy != SCHED_OTHER) {
      // Back to the policy the thread had: entering SCHED_IDLE or SCHED_BATCH needs no privilege.
      (void)setPolicy(oldPolicy);
    }
    return refused(reasonFor(err), err);
  }
  return okResult(level);
}

IoPriorityResult setIoPriority(IoPriority io) {
  const bool lower = io == IoPriority::kLowest;
  if (syscall(
          SYS_ioprio_set,
          kIoprioWhoProcess,
          static_cast<int>(currentTid()),
          (lower ? kIoprioClassIdle : kIoprioClassNone) << kIoprioClassShift) != 0) {
    const int err = errno;
    return IoPriorityResult{currentIo(), reasonFor(err), err};
  }
  g_ioLowered = lower;
  return IoPriorityResult{io, PriorityStatus::kOk, 0};
}

CpuPriorityState cpuPriority() {
  const int policy = currentPolicy();
  if (policy == SCHED_IDLE) {
    return {CpuPriority::kBackground, CpuPriorityState::kExact};
  }
  if (policy == SCHED_BATCH) {
    return {CpuPriority::kLow, CpuPriorityState::kNearest};
  }
  if (policy != SCHED_OTHER) {
    // SCHED_FIFO, SCHED_RR, SCHED_DEADLINE (real-time).
    return {CpuPriority::kHigh, CpuPriorityState::kNearest};
  }
  errno = 0;
  const int nice = getpriority(PRIO_PROCESS, currentTid());
  switch (nice) {
    case 10:
      return {CpuPriority::kLow, CpuPriorityState::kExact};
    case 0:
      return {CpuPriority::kNormal, CpuPriorityState::kExact};
    case -10:
      return {CpuPriority::kHigh, CpuPriorityState::kExact};
    default:
      return {
          nice >= 5        ? CpuPriority::kLow
              : nice <= -5 ? CpuPriority::kHigh
                           : CpuPriority::kNormal,
          CpuPriorityState::kNearest};
  }
}
#elif defined(__APPLE__)
namespace {
qos_class_t qosFor(CpuPriority level) {
  switch (level) {
    case CpuPriority::kBackground:
      return QOS_CLASS_BACKGROUND;
    case CpuPriority::kLow:
      return QOS_CLASS_UTILITY;
    case CpuPriority::kNormal:
      return QOS_CLASS_DEFAULT;
    case CpuPriority::kHigh:
      return QOS_CLASS_USER_INTERACTIVE;
  }
  return QOS_CLASS_DEFAULT;
}
} // namespace

// A thread under a Mach scheduling policy (time-constraint, or the precedence policy the deprecated
// setCurrentThreadPriority() sets) is out of QoS for good: XNU refuses every QoS change with EPERM,
// even after a return to the standard policy. Under the time-constraint policy (real-time audio,
// the deprecated kRealtime) it is left alone, as on Linux and FreeBSD.
CpuPriorityResult setCpuPriority(CpuPriority level) {
  if (underTimeConstraintPolicy(pthread_mach_thread_np(pthread_self()))) {
    return refused(PriorityStatus::kRealtimePolicy, 0);
  }
  if (int err = pthread_set_qos_class_self_np(qosFor(level), 0)) {
    if (err == EPERM && qos_class_self() == QOS_CLASS_UNSPECIFIED) {
      return refused(PriorityStatus::kUnsupported, err);
    }
    return refused(err == EPERM ? PriorityStatus::kNoPermission : PriorityStatus::kFailed, err);
  }
  return okResult(level);
}

// A thread-scoped disk policy (setiopolicy_np) takes the thread out of QoS: XNU drops its QoS
// class, and later QoS changes fail with EPERM. The QoS classes already carry their own I/O
// priority (background and utility are throttled), so kLowest is not offered separately.
IoPriorityResult setIoPriority(IoPriority io) {
  if (io == IoPriority::kLowest) {
    return IoPriorityResult{IoPriority::kDefault, PriorityStatus::kUnsupported, 0};
  }
  return IoPriorityResult{IoPriority::kDefault, PriorityStatus::kOk, 0};
}

CpuPriorityState cpuPriority() {
  if (underTimeConstraintPolicy(pthread_mach_thread_np(pthread_self()))) {
    return {CpuPriority::kHigh, CpuPriorityState::kNearest};
  }
  switch (qos_class_self()) {
    case QOS_CLASS_BACKGROUND:
      return {CpuPriority::kBackground, CpuPriorityState::kExact};
    case QOS_CLASS_UTILITY:
      return {CpuPriority::kLow, CpuPriorityState::kExact};
    case QOS_CLASS_DEFAULT:
      return {CpuPriority::kNormal, CpuPriorityState::kExact};
    case QOS_CLASS_USER_INTERACTIVE:
      return {CpuPriority::kHigh, CpuPriorityState::kExact};
    case QOS_CLASS_USER_INITIATED:
      return {CpuPriority::kHigh, CpuPriorityState::kNearest};
    default:
      return {CpuPriority::kNormal, CpuPriorityState::kNearest};
  }
}
#elif defined(_WIN32)
namespace {
int windowsLevelFor(CpuPriority level) {
  switch (level) {
    case CpuPriority::kBackground:
      return THREAD_PRIORITY_IDLE;
    case CpuPriority::kLow:
      return THREAD_PRIORITY_BELOW_NORMAL;
    case CpuPriority::kNormal:
      return THREAD_PRIORITY_NORMAL;
    case CpuPriority::kHigh:
      return THREAD_PRIORITY_HIGHEST;
  }
  return THREAD_PRIORITY_NORMAL;
}

PriorityStatus reasonFor(DWORD err) {
  return err == ERROR_ACCESS_DENIED ? PriorityStatus::kNoPermission : PriorityStatus::kFailed;
}
} // namespace

CpuPriorityResult setCpuPriority(CpuPriority level) {
  // Only the thread's priority: never the process's priority class.
  if (!SetThreadPriority(GetCurrentThread(), windowsLevelFor(level))) {
    const DWORD err = GetLastError();
    return refused(reasonFor(err), static_cast<int>(err));
  }
  return okResult(level);
}

IoPriorityResult setIoPriority(IoPriority io) {
  const bool lower = io == IoPriority::kLowest;
  // Background mode fails when begun or ended twice, hence the flag.
  if (lower != g_ioLowered &&
      !SetThreadPriority(
          GetCurrentThread(), lower ? THREAD_MODE_BACKGROUND_BEGIN : THREAD_MODE_BACKGROUND_END)) {
    const DWORD err = GetLastError();
    // Already in (or out of) background mode, begun or ended outside dispenso: the thread has what
    // was asked for.
    if (err !=
        (lower ? ERROR_PROCESS_MODE_ALREADY_BACKGROUND : ERROR_PROCESS_MODE_NOT_BACKGROUND)) {
      return IoPriorityResult{currentIo(), reasonFor(err), static_cast<int>(err)};
    }
  }
  g_ioLowered = lower;
  return IoPriorityResult{io, PriorityStatus::kOk, 0};
}

CpuPriorityState cpuPriority() {
  switch (GetThreadPriority(GetCurrentThread())) {
    case THREAD_PRIORITY_IDLE:
      return {CpuPriority::kBackground, CpuPriorityState::kExact};
    case THREAD_PRIORITY_LOWEST:
      return {CpuPriority::kLow, CpuPriorityState::kNearest};
    case THREAD_PRIORITY_BELOW_NORMAL:
      return {CpuPriority::kLow, CpuPriorityState::kExact};
    case THREAD_PRIORITY_NORMAL:
      return {CpuPriority::kNormal, CpuPriorityState::kExact};
    case THREAD_PRIORITY_HIGHEST:
      return {CpuPriority::kHigh, CpuPriorityState::kExact};
    case THREAD_PRIORITY_ABOVE_NORMAL:
    case THREAD_PRIORITY_TIME_CRITICAL:
      return {CpuPriority::kHigh, CpuPriorityState::kNearest};
    default:
      return {CpuPriority::kNormal, CpuPriorityState::kNearest};
  }
}
#elif defined(__FreeBSD__)
// FreeBSD's nice value belongs to the whole process, so the only per-thread controls are the
// rtprio classes: idle for kBackground and normal for kNormal. kLow and kHigh have no per-thread
// equivalent (real-time is not kHigh: it needs privilege and outranks the system's own threads).
CpuPriorityResult setCpuPriority(CpuPriority level) {
  struct rtprio rtp;
  switch (level) {
    case CpuPriority::kBackground:
      rtp.type = RTP_PRIO_IDLE;
      rtp.prio = RTP_PRIO_MAX;
      break;
    case CpuPriority::kNormal:
      rtp.type = RTP_PRIO_NORMAL;
      rtp.prio = 0;
      break;
    case CpuPriority::kLow:
    case CpuPriority::kHigh:
      return refused(PriorityStatus::kUnsupported, 0);
  }
  struct rtprio old;
  if (rtprio_thread(RTP_LOOKUP, 0, &old) == 0 && old.type != RTP_PRIO_NORMAL &&
      old.type != RTP_PRIO_IDLE) {
    return refused(PriorityStatus::kRealtimePolicy, 0);
  }
  if (rtprio_thread(RTP_SET, 0, &rtp) != 0) {
    const int err = errno;
    return refused(err == EPERM ? PriorityStatus::kNoPermission : PriorityStatus::kFailed, err);
  }
  return okResult(level);
}

IoPriorityResult setIoPriority(IoPriority io) {
  if (io == IoPriority::kLowest) {
    return IoPriorityResult{IoPriority::kDefault, PriorityStatus::kUnsupported, 0};
  }
  return IoPriorityResult{IoPriority::kDefault, PriorityStatus::kOk, 0};
}

CpuPriorityState cpuPriority() {
  struct rtprio rtp;
  if (rtprio_thread(RTP_LOOKUP, 0, &rtp) != 0) {
    return {CpuPriority::kNormal, CpuPriorityState::kUnknown};
  }
  switch (rtp.type) {
    case RTP_PRIO_IDLE:
      return {CpuPriority::kBackground, CpuPriorityState::kExact};
    case RTP_PRIO_NORMAL:
      return {CpuPriority::kNormal, CpuPriorityState::kExact};
    default:
      return {CpuPriority::kHigh, CpuPriorityState::kNearest};
  }
}
#else
CpuPriorityResult setCpuPriority(CpuPriority level) {
  (void)level;
  return refused(PriorityStatus::kUnsupported, 0);
}

IoPriorityResult setIoPriority(IoPriority io) {
  if (io == IoPriority::kLowest) {
    return IoPriorityResult{IoPriority::kDefault, PriorityStatus::kUnsupported, 0};
  }
  return IoPriorityResult{IoPriority::kDefault, PriorityStatus::kOk, 0};
}

CpuPriorityState cpuPriority() {
  return {CpuPriority::kNormal, CpuPriorityState::kUnknown};
}
#endif // platform

} // namespace dispenso
