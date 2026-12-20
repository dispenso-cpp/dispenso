/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

/**
 * @file priority.h
 * @ingroup group_util
 *
 * Setting the calling thread's CPU priority (setCpuPriority(), cpuPriority()) and I/O priority
 * (setIoPriority()).
 *
 * Each call changes only the calling thread, on every platform, and the result says what the
 * thread has and, when that is not what was asked for, why.  Levels are relative to the process's
 * ordinary threads: kNormal is how a thread runs by default; kLow and kBackground give way to
 * other work under contention; kHigh runs ahead of normal threads where the OS allows it. Real-time
 * scheduling (deadlines, periods) is not a level; set it with the platform's own API.
 *
 * What each level does, by platform:
 *
 * | Level       | Linux                      | macOS QoS        | Windows      | FreeBSD       |
 * |-------------|----------------------------|------------------|--------------|---------------|
 * | kBackground | SCHED_IDLE                 | background       | IDLE         | idle rtprio   |
 * | kLow        | nice 10                    | utility          | BELOW_NORMAL | not supported |
 * | kNormal     | SCHED_OTHER, nice 0        | default          | NORMAL       | normal rtprio |
 * | kHigh       | nice -10 (needs privilege) | user-interactive | HIGHEST      | not supported |
 *
 * setIoPriority(IoPriority::kLowest) puts the thread's I/O in the lowest class: the idle I/O class
 * on Linux, and background mode on Windows (which also lowers the thread's CPU and memory priority
 * until setIoPriority(IoPriority::kDefault), so a background-mode thread that holds a lock other
 * threads need stalls them). It is not supported on macOS, where a thread-scoped disk policy takes
 * the thread out of QoS; there the QoS classes carry their own I/O priority (background and
 * utility are throttled). Nor on FreeBSD.
 *
 * @note On Linux a thread without CAP_SYS_NICE (or a raised RLIMIT_NICE) can lower its level but
 * not raise it again: from kLow back to kNormal, or out of kBackground, the call reports
 * PriorityStatus::kNoPermission and the thread keeps the level it had.  A thread under a real-time
 * policy is left alone: setCpuPriority() reports PriorityStatus::kRealtimePolicy.  FreeBSD sets a
 * nice value only for a whole process, so kLow and kHigh are not supported there; kBackground
 * needs privilege unless the security.bsd.unprivileged_idprio sysctl is set.
 *
 * @note On macOS kNormal is the default QoS class, which is where threads start; a GUI app's main
 * thread starts at user-interactive and reads as kHigh, so setCpuPriority(CpuPriority::kNormal)
 * lowers it.  A thread put under a Mach scheduling policy (the time-constraint policy of real-time
 * audio, or the precedence policy the deprecated setCurrentThreadPriority() sets) leaves QoS for
 * good: under the time-constraint policy setCpuPriority() reports PriorityStatus::kRealtimePolicy,
 * otherwise PriorityStatus::kUnsupported.
 *
 * @note New threads inherit their creator's level on Linux (nice value, scheduling policy and I/O
 * class alike), but not on macOS or Windows, where they start at kNormal.  On Linux, then, threads
 * that dispenso creates lazily (the global thread pool's, the global TimedTaskScheduler's) keep the
 * level of the thread that first used them, and without privilege cannot be raised from kLow or
 * kBackground later.  Use them first from a thread at kNormal, or set the level on the threads
 * that need it.
 **/

#pragma once

#include <dispenso/platform.h>

namespace dispenso {

/**
 * A CPU priority level for the calling thread (see setCpuPriority()).  Levels are relative to the
 * process's ordinary threads, in increasing order.  Later releases may add levels between these,
 * so do not rely on the enumerators' numeric values.
 **/
enum class CpuPriority {
  /** Runs only when the CPU would otherwise be idle, where the OS has such a class. */
  kBackground,
  /** Gives way to normal threads under contention. */
  kLow,
  /** How a thread runs by default. */
  kNormal,
  /** Runs ahead of normal threads under contention, and is woken sooner where the OS offers it. */
  kHigh
};

/**
 * The calling thread's I/O priority (see setIoPriority()).
 **/
enum class IoPriority {
  /** I/O priority as the OS derives it (from the thread's CPU priority, on most platforms). */
  kDefault,
  /** I/O in the lowest class too (see priority.h for what that means on each platform). */
  kLowest
};

/**
 * Whether a priority change was applied and, if not, why.
 **/
enum class PriorityStatus {
  /** The priority asked for was applied. */
  kOk,
  /** The OS refused: the change needs a privilege the thread does not have. */
  kNoPermission,
  /**
   * This platform has no per-thread way to apply the priority, or (macOS) the thread is under a
   * Mach scheduling policy, which takes it out of QoS for good (see priority.h).
   **/
  kUnsupported,
  /**
   * The thread is under a real-time policy, which setCpuPriority() does not replace; leave it
   * with the platform's API first.
   **/
  kRealtimePolicy,
  /** The OS refused for another reason; the result's osError says which. */
  kFailed
};

/**
 * The calling thread's CPU priority as the OS reports it.
 **/
struct CpuPriorityState {
  /** How level relates to what the OS reports. */
  enum Match {
    /** The thread is exactly at level. */
    kExact,
    /**
     * The thread was set, outside dispenso, to something no level matches (for example a nice
     * value of -5, SCHED_BATCH or a real-time policy on Linux, or a QoS class such as
     * user-initiated on macOS); level is the nearest.
     **/
    kNearest,
    /** This platform cannot report it; level is kNormal. */
    kUnknown
  };
  /** The level the thread is at, or the nearest one (see match). */
  CpuPriority level;
  /** Whether level is exact, the nearest, or unknown. */
  Match match;
};

/**
 * The result of setCpuPriority(), explaining what occurred.
 **/
struct CpuPriorityResult {
  /**
   * The level the thread is at after the call (on failure, the level it kept, or the nearest one:
   * see match).
   **/
  CpuPriority applied;
  /**
   * Whether applied is exactly where the thread is (always on success), the nearest level, or
   * unknown, as cpuPriority() reports it.
   **/
  CpuPriorityState::Match match;
  /** kOk, or why applied is not the level asked for. */
  PriorityStatus status;
  /** errno or GetLastError() from the refusing call when status is not kOk; otherwise 0. */
  int osError;
  /** @return Whether the level asked for was applied. */
  explicit operator bool() const {
    return status == PriorityStatus::kOk;
  }
};

/**
 * Set the calling thread's CPU priority.  Changes only the calling thread, and not its I/O
 * priority (see setIoPriority()).  On failure the thread keeps the level it had.
 *
 * @param level The CPU priority level.
 * @return What was applied, and why not when the request was refused.
 *
 * @note This is a system call (a few microseconds).  A task on a pool thread that calls it changes
 * that pool thread for every later task too.
 **/
DISPENSO_DLL_ACCESS CpuPriorityResult setCpuPriority(CpuPriority level);

/**
 * The result of setIoPriority(), explaining what occurred.
 **/
struct IoPriorityResult {
  /** The I/O priority the thread has after the call (on failure, the one it kept). */
  IoPriority applied;
  /** kOk, or why applied is not the I/O priority asked for. */
  PriorityStatus status;
  /** errno or GetLastError() from the refusing call when status is not kOk; otherwise 0. */
  int osError;
  /** @return Whether the I/O priority asked for was applied. */
  explicit operator bool() const {
    return status == PriorityStatus::kOk;
  }
};

/**
 * Set the calling thread's I/O priority.  Changes only the calling thread, and not its CPU
 * priority (except on Windows, see priority.h).  On failure the thread keeps the I/O priority it
 * had.
 *
 * @param io IoPriority::kLowest for the lowest I/O class; IoPriority::kDefault to return to the
 * priority the OS derives.
 * @return What was applied, and why not when the request was refused.
 **/
DISPENSO_DLL_ACCESS IoPriorityResult setIoPriority(IoPriority io);

/**
 * Read the calling thread's CPU priority from the OS.
 **/
DISPENSO_DLL_ACCESS CpuPriorityState cpuPriority();

/**
 * A thread priority setting.  Enum values in increasing order of priority.
 *
 * What each level does, by platform:
 * - Linux: kLow is nice 10, kNormal nice 0, kHigh nice -20 with CAP_SYS_NICE (otherwise as low as
 *   RLIMIT_NICE allows, and false where it allows nothing below 0, the default), kRealtime
 *   SCHED_FIFO at priority 99 (needs CAP_SYS_NICE or RLIMIT_RTPRIO). The nice value is the
 *   thread's own. Lowering it back needs the same permission as kHigh, so without it a thread set
 *   to kLow cannot return to kNormal.
 * - macOS: Mach thread precedence (importance 20, 37, 63); kRealtime adds a time-constraint policy
 *   of 1 ms of computation per 10 ms, under which a thread that computes longer is demoted.
 * - Windows: kLow and kNormal set the thread's priority (lowest, normal). kHigh and kRealtime set
 *   it to highest and also change the priority class of the whole process, every thread in it
 *   included, to high or to realtime (realtime only in an elevated process).
 * - FreeBSD: kLow, kNormal and kHigh behave alike; kRealtime is an rtprio real-time priority.
 *
 * @deprecated Use CpuPriority with setCpuPriority().  ThreadPriority, the functions that take it
 * and TimedTaskScheduler's constructor taking it are removed in 2.0.  On macOS a thread that has
 * used setCurrentThreadPriority() is out of QoS, and setCpuPriority() cannot change it (see
 * priority.h), so move a thread's every call at once.  (The enum carries no
 * deprecation attribute so that declarations mentioning it do not warn; using it with any of those
 * functions does.)
 **/
enum class ThreadPriority { kLow, kNormal, kHigh, kRealtime };

/**
 * Access the current thread priority as set by setCurrentThreadPriority.
 *
 * @return The priority of the current thread
 *
 * @note If the current thread priority has been set via a platform-specific mechanism, this may
 * return an incorrect value.
 **/
DISPENSO_DEPRECATED("Use cpuPriority(). getCurrentThreadPriority() is removed in 2.0.")
DISPENSO_DLL_ACCESS ThreadPriority getCurrentThreadPriority();

/**
 * Set the current thread's priority
 *
 * @param prio The priority to set to
 *
 * @return true if the priority was applied, false otherwise.  On failure the thread keeps the
 * priority it had, except on Linux, where a thread leaving kRealtime returns to normal scheduling
 * even if its nice value then cannot be set.
 **/
DISPENSO_DEPRECATED(
    "Use setCpuPriority(), which changes only the calling thread on every platform. "
    "setCurrentThreadPriority() is removed in 2.0.")
DISPENSO_DLL_ACCESS bool setCurrentThreadPriority(ThreadPriority prio);

} // namespace dispenso
