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
 * Setting the calling thread's CPU priority: setCpuPriority() and cpuPriority().
 *
 * Each level changes only the calling thread, on every platform, and the result says what the
 * thread got and, when that is not what was asked for, why.  Levels are relative to the process's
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
 * IoPriority::kLowest also puts the thread's I/O in the lowest class: the idle I/O class on Linux,
 * I/O throttling on macOS, and background mode on Windows (which also lowers the thread's CPU and
 * memory priority, so a background-mode thread that holds a lock other threads need stalls them).
 *
 * @note On Linux a thread without CAP_SYS_NICE (or a raised RLIMIT_NICE) can lower its level but
 * not raise it again: from kLow back to kNormal, or out of kBackground, the call reports
 * PriorityResult::kNoPermission and the thread keeps the level it had.  FreeBSD sets a nice value
 * only for a whole process, so kLow and kHigh are not supported there; kBackground needs
 * privilege unless the security.bsd.unprivileged_idprio sysctl is set.
 *
 * @note setCurrentThreadPriority(), getCurrentThreadPriority() and ThreadPriority are deprecated
 * and removed in 2.0: one four-level scale cannot express what the platforms offer, and on Windows
 * their kHigh and kRealtime change the priority class of the whole process.
 **/

#pragma once

#include <dispenso/platform.h>

namespace dispenso {

/**
 * A CPU priority level for the calling thread (see setCpuPriority()).  Levels are relative to the
 * process's ordinary threads, in increasing order.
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
 * The calling thread's I/O priority, set alongside its CPU priority (see setCpuPriority()).
 **/
enum class IoPriority {
  /** Leaves I/O priority as the OS derives it; undoes kLowest if this thread had it. */
  kDefault,
  /** I/O in the lowest class too (see priority.h for what that means on each platform). */
  kLowest
};

/**
 * What setCpuPriority() did.
 **/
struct PriorityResult {
  /** Why the thread did not get the level it asked for. */
  enum Reason {
    /** The level asked for was applied. */
    kOk,
    /** The OS refused: the change needs a privilege the thread does not have. */
    kNoPermission,
    /** This platform has no per-thread way to apply the level. */
    kUnsupported,
    /** The OS refused for another reason; osError says which. */
    kFailed
  };
  /** The level the thread is at after the call (on failure, the level it kept). */
  CpuPriority applied;
  /** kOk, or why applied is not the level asked for. */
  Reason reason;
  /** errno or GetLastError() from the refusing call when reason is not kOk; otherwise 0. */
  int osError;
  /** @return Whether the level asked for was applied. */
  explicit operator bool() const {
    return reason == kOk;
  }
};

/**
 * Set the calling thread's CPU priority, and optionally its I/O priority.  Changes only the
 * calling thread.  On failure the thread keeps the level it had.
 *
 * @param level The CPU priority level.
 * @param io IoPriority::kLowest to put the thread's I/O in the lowest class as well;
 * IoPriority::kDefault (the default) undoes an earlier kLowest and otherwise leaves I/O alone.
 * @return What was applied, and why not when the request was refused.
 *
 * @note This is a system call (a few microseconds).  A task on a pool thread that calls it changes
 * that pool thread for every later task too.
 **/
DISPENSO_DLL_ACCESS PriorityResult
setCpuPriority(CpuPriority level, IoPriority io = IoPriority::kDefault);

/**
 * The calling thread's CPU priority as the OS reports it.
 **/
struct CpuPriorityState {
  /** The level the thread is at, or the nearest one when other is true. */
  CpuPriority level;
  /**
   * True when the thread was set, outside dispenso, to something no level matches (for example a
   * nice value of -5 or a real-time policy on Linux, or a QoS class such as user-initiated on
   * macOS).
   **/
  bool other;
};

/**
 * Read the calling thread's CPU priority from the OS.  Where the OS cannot report it (FreeBSD
 * normal-class threads, unsupported platforms) this is kNormal.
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
 * and TimedTaskScheduler's constructor taking it are removed in 2.0.  (The enum carries no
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
