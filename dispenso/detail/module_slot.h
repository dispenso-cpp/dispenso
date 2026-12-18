/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once

#include <dispenso/platform.h>

namespace dispenso {
namespace detail {

// A pointer to the calling thread's T, a per-thread record the library owns: header code fetches
// the pointer from the library once per thread, then reads the slot. The record is one per thread
// across all modules (executables and shared libraries using dispenso). Header code keeps no state
// of its own (no static or thread-local variables): it reaches state through records like these.
//
// On Windows and Apple each module has its own slot (see DISPENSO_MODULE_TLS and
// DISPENSO_THREAD_SLOT_BLOCK). Elsewhere the slots are one block, g_threadSlots, defined once (see
// DISPENSO_SLOT_TLS), so a slot filled by one module is filled for all of them.
#if !DISPENSO_THREAD_SLOT_BLOCK
template <typename T>
struct ModuleSlot {
  // MSVC checks the module's __tls_guard before every access to a thread-local static data member
  // of a class template (it may need dynamic initialization); a function-local thread-local with
  // a constant initializer needs no check. Hidden, so its slot is the module's own.
  DISPENSO_MODULE_LOCAL DISPENSO_INLINE static T*& get() {
    static DISPENSO_MODULE_TLS T* ptr = nullptr;
    return ptr;
  }
};
struct ThreadState;
struct PerThreadInfo;
struct ThreadTaskStack;
struct RegionContext;
struct SmallBufferThreadCaches;
class JobScratch;
// Clears the calling module's slots (the library's, when the library calls it); other modules'
// slots keep pointing at the freed state, so a module must not use dispenso on a thread after the
// thread's state is freed at exit.
DISPENSO_INLINE void clearThreadSlots() {
  ModuleSlot<ThreadState>::get() = nullptr;
  ModuleSlot<PerThreadInfo>::get() = nullptr;
  ModuleSlot<ThreadTaskStack>::get() = nullptr;
  ModuleSlot<RegionContext>::get() = nullptr;
  ModuleSlot<SmallBufferThreadCaches>::get() = nullptr;
  ModuleSlot<JobScratch>::get() = nullptr;
}
#else
struct ThreadState;
struct PerThreadInfo;
struct ThreadTaskStack;
struct RegionContext;
struct SmallBufferThreadCaches;
class JobScratch;

// Every module's slots, in one block defined once (see DISPENSO_SLOT_TLS). All null until the
// thread's first use, and null again once the thread's state is freed at thread exit.
struct ThreadSlots {
  ThreadState* state;
  PerThreadInfo* info;
  ThreadTaskStack* taskStack;
  RegionContext* region;
  SmallBufferThreadCaches* caches;
  JobScratch* jobScratch;
};
// Exported from the shared library (one block for every module); hidden in the static library, so
// that two copies of dispenso linked into separate shared objects keep their own. The hiding is on
// the definition only (thread_state.cpp): a declaration marked hidden could not link against
// libdispenso.so from code built without DISPENSO_SHARED_LIB.
extern DISPENSO_SLOT_TLS DISPENSO_DLL_ACCESS ThreadSlots g_threadSlots;

template <typename T>
struct ModuleSlot;
#define DISPENSO_THREAD_SLOT(T, member)       \
  template <>                                \
  struct ModuleSlot<T> {                     \
    DISPENSO_INLINE static T*& get() {       \
      return g_threadSlots.member;           \
    }                                        \
  }
DISPENSO_THREAD_SLOT(ThreadState, state);
DISPENSO_THREAD_SLOT(PerThreadInfo, info);
DISPENSO_THREAD_SLOT(ThreadTaskStack, taskStack);
DISPENSO_THREAD_SLOT(RegionContext, region);
DISPENSO_THREAD_SLOT(SmallBufferThreadCaches, caches);
DISPENSO_THREAD_SLOT(JobScratch, jobScratch);
#undef DISPENSO_THREAD_SLOT

// Clears every module's slots (they are one block).
DISPENSO_INLINE void clearThreadSlots() {
  g_threadSlots = ThreadSlots{};
}
#endif // !DISPENSO_THREAD_SLOT_BLOCK

} // namespace detail
} // namespace dispenso
