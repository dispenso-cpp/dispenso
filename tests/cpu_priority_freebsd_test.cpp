/*
 * Copyright (c) The dispenso Authors.
 *
 * SPDX-License-Identifier: MIT
 */

// FreeBSD checks of setCpuPriority() and cpuPriority(); the portable ones are in
// cpu_priority_test.cpp.

#if defined(__FreeBSD__)
#include <dispenso/priority.h>

#include <gtest/gtest.h>

#include "cpu_priority_test_util.h"

using dispenso::CpuPriority;
using dispenso::PriorityStatus;

TEST(CpuPriority, FreeBsdLowAndHighUnsupported) {
  onNewThread([]() {
    EXPECT_EQ(dispenso::setCpuPriority(CpuPriority::kLow).status, PriorityStatus::kUnsupported);
    EXPECT_EQ(dispenso::setCpuPriority(CpuPriority::kHigh).status, PriorityStatus::kUnsupported);
    EXPECT_TRUE(dispenso::setCpuPriority(CpuPriority::kNormal));
  });
}
#endif // __FreeBSD__
