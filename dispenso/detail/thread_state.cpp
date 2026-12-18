/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#include <dispenso/detail/thread_state.h>

#include <cassert>
#include <new>

#if !defined(_WIN32)
#include <pthread.h>
#endif // !_WIN32

namespace dispenso {
namespace detail {

#if DISPENSO_THREAD_SLOT_BLOCK
#if defined(DISPENSO_SHARED_LIB)
DISPENSO_SLOT_TLS ThreadSlots g_threadSlots = {};
#else
// Hidden in the static library (see the declaration).
DISPENSO_MODULE_LOCAL DISPENSO_SLOT_TLS ThreadSlots g_threadSlots = {};
#endif // DISPENSO_SHARED_LIB
#endif // DISPENSO_THREAD_SLOT_BLOCK

namespace {
void destroyThreadState(void* p) {
  ThreadState* s = static_cast<ThreadState*>(p);
  // The cleanups may use the state (a flush reaches its cache entry), so the slots stay set until
  // they are done.
  for (size_t i = 0; i < kNumSmallBufferOrdinals; ++i) {
    if (s->sbQueuing[i] != nullptr) {
      s->sbQueuingDestroy[i](s->sbQueuing[i]);
      s->sbQueuing[i] = nullptr;
    }
  }
  releaseThreadCounterPages(*s);
  for (size_t i = 0; i < kNumSmallBufferOrdinals; ++i) {
    alignedFree(s->sbBuffers[i]);
  }
  s->~ThreadState(); // the job scratch returns its blocks
  clearThreadSlots();
  alignedFree(s);
}

#if defined(_WIN32)
// Frees the thread's state when the thread's thread-locals are destroyed. A use after that (from
// another thread-local's destructor) allocates a state that is not freed: the reaper is gone.
DISPENSO_THREAD_LOCAL bool t_reaped = false;
struct ThreadStateReaper {
  ThreadState* state = nullptr;
  ~ThreadStateReaper() {
    t_reaped = true;
    if (state != nullptr) {
      destroyThreadState(state);
    }
  }
};
thread_local ThreadStateReaper t_reaper;

void freeAtThreadExit(ThreadState* s) {
  if (!t_reaped) {
    t_reaper.state = s;
  }
}
#else
// Key destructors run after the thread's C++ thread-local destructors, which may still use
// dispenso; a use after this one allocates a new state, and the key's destructor runs again.
pthread_key_t threadStateKey() {
  static const pthread_key_t key = []() {
    pthread_key_t k;
    int rc = pthread_key_create(&k, destroyThreadState);
    (void)rc;
    assert(rc == 0);
    return k;
  }();
  return key;
}

void freeAtThreadExit(ThreadState* s) {
  pthread_setspecific(threadStateKey(), s);
}
#endif // _WIN32
} // namespace

// Each thread's state on pages of its own: packed next to other threads' states (three fit in a
// page) or the pool's data, it slowed idle_pool's mostly_idle at 4-8 threads by up to 9%.
constexpr size_t kThreadStatePage = 4096;

ThreadState* createThreadState() {
  void* mem = alignedMallocOrThrow(
      (sizeof(ThreadState) + kThreadStatePage - 1) & ~(kThreadStatePage - 1), kThreadStatePage);
  ThreadState* s = new (mem) ThreadState();
  freeAtThreadExit(s);
  ModuleSlot<ThreadState>::get() = s;
  return s;
}

PerThreadInfo& PerPoolPerThreadInfo::infoImpl() {
  return threadState().info;
}

RegionContext& regionContextImpl() {
  return threadState().region;
}

JobScratch& jobScratchImpl() {
  return threadState().jobScratch;
}

} // namespace detail
} // namespace dispenso
