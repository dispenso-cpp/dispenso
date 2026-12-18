/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

// Library-internal: included only by the library's own sources.

#pragma once

#include <cstdint>

#include <dispenso/detail/job_region.h>
#include <dispenso/detail/job_scratch.h>
#include <dispenso/detail/module_slot.h>
#include <dispenso/detail/per_thread_info.h>
#include <dispenso/detail/weyl_probe.h>
#include <dispenso/priority.h>
#include <dispenso/small_buffer_allocator.h>
#include <dispenso/task_set.h>

namespace dispenso {
namespace detail {

struct ThreadCounterPages;
struct RunningTimedTask;

// Everything the library keeps per thread, in one block laid out by when it is used, so a task's
// run touches few lines. Header code reaches its records (PerThreadInfo, the task stack, the
// region context, the small-buffer caches) through their own slots (see ModuleSlot), filled from
// here.
struct DISPENSO_CACHELINE_ALIGNED ThreadState {
  // Every schedule and every inline task.
  PerThreadInfo info;

  // Running a task set's task: the task stack's depth and innermost sets (pushed and popped
  // around every task) beside a concurrent set's work-stealing state (the pop floor and victim
  // sequence, when helping and stealing).
  alignas(kCacheLineSize) int64_t popFloor = INT64_MIN;
  WeylProbe probe;
  ThreadTaskStack taskStack;
  // Every task set's construction and destruction: its counter page.
  ThreadCounterPages* counterPages = nullptr;
  // Set once the thread's counter pages are released (thread exit).
  bool counterPagesGone = false;

  // Every region task.
  alignas(kCacheLineSize) RegionContext region;

  // Every small-buffer allocation and free: the cache entry of the buffer's size.
  alignas(kCacheLineSize) SmallBufferThreadCaches caches = {};
  bool cachesBound = false;

  // An idle worker's look at the fork-join job entries (ThreadPool::helpOpenJobs): the pool, and
  // the generation of each slot's job this thread found nothing to take in.
  alignas(kCacheLineSize) const void* openJobsPool = nullptr;
  uint64_t openJobsSeen[8] = {};

  // Rarely used: the fork-join job whose slot this thread runs, innermost (its job entry and
  // generation; see ThreadPool::forkJoinRun), the thread's id (threadId()), the timed tasks it is
  // running, and the deprecated ThreadPriority it was set to.
  alignas(kCacheLineSize) const void* runningJobSlot = nullptr;
  uint64_t runningJobGen = 0;
  uint64_t threadId = ~uint64_t{0};
  RunningTimedTask* runningTimedTasks = nullptr;
  ThreadPriority legacyPriority = ThreadPriority::kNormal;

#if DISPENSO_THREAD_SLOT_BLOCK
  // Fork-join scratch (see JobScratch), reached from header code through its slot.
  JobScratch jobScratch;
#endif // DISPENSO_THREAD_SLOT_BLOCK

#if DISPENSO_THREAD_SLOT_BLOCK
  // Off TLS (see DISPENSO_SLOT_TLS), allocated on first use and freed at thread exit: each small
  // buffer size's cached buffers and count, and its queuing data (tokens for the central store)
  // with the function that destroys it (flushing the buffers back).
  char** sbBuffers[kNumSmallBufferOrdinals] = {};
  size_t sbCount[kNumSmallBufferOrdinals] = {};
  void* sbQueuing[kNumSmallBufferOrdinals] = {};
  void (*sbQueuingDestroy[kNumSmallBufferOrdinals])(void*) = {};
#endif // DISPENSO_THREAD_SLOT_BLOCK
};

#if !DISPENSO_THREAD_SLOT_BLOCK
// The calling thread's block.
extern DISPENSO_THREAD_LOCAL ThreadState g_threadState;

DISPENSO_INLINE ThreadState& threadState() {
  return g_threadState;
}
#else
// Allocates the calling thread's block and fills its slot; freed at thread exit (a later use on
// the exiting thread allocates a new one).
ThreadState* createThreadState();

DISPENSO_INLINE ThreadState& threadState() {
  ThreadState* s = ModuleSlot<ThreadState>::get();
  if (DISPENSO_EXPECT(s == nullptr, false)) {
    s = createThreadState();
  }
  return *s;
}

// Thread-exit cleanups of state kept elsewhere (task_set_base.cpp).
void releaseThreadCounterPages(ThreadState& s);
#endif // !DISPENSO_THREAD_SLOT_BLOCK

} // namespace detail
} // namespace dispenso
