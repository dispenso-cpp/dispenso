/*
 * Copyright (c) The dispenso Authors.
 *
 * SPDX-License-Identifier: MIT
 */

// Windows checks of setCpuPriority() and cpuPriority(); the portable ones are in
// cpu_priority_test.cpp.

#if defined(_WIN32)
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#include <Windows.h>

#include <dispenso/priority.h>

#include <gtest/gtest.h>

#include "cpu_priority_test_util.h"

using dispenso::CpuPriority;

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
  // The process's priority class never moves (1.x's ThreadPriority::kHigh changed it).
  EXPECT_EQ(GetPriorityClass(GetCurrentProcess()), processClass);
}
#endif // _WIN32
