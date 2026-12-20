/*
 * Copyright (c) The dispenso Authors.
 *
 * SPDX-License-Identifier: MIT
 */

// macOS checks of setCpuPriority() and cpuPriority(); the portable ones are in
// cpu_priority_test.cpp.

#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#include <pthread.h>

#include <dispenso/priority.h>

#include <gtest/gtest.h>

#include "cpu_priority_test_util.h"

using dispenso::CpuPriority;
using dispenso::CpuPriorityResult;
using dispenso::CpuPriorityState;
using dispenso::IoPriority;
using dispenso::PriorityStatus;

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
