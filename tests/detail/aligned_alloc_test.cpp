/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

// detail::alignedMallocOrThrow.

#include <dispenso/util.h>

#include <cstdint>
#include <new>

#include <gtest/gtest.h>

TEST(Util, AlignedMallocOrThrowAligns) {
  void* ptr = dispenso::detail::alignedMallocOrThrow(256, 128);
  ASSERT_NE(ptr, nullptr);
  EXPECT_EQ(reinterpret_cast<uintptr_t>(ptr) % 128, 0u);
  dispenso::detail::alignedFree(ptr);
}

#if defined(__cpp_exceptions)
TEST(Util, AlignedMallocOrThrowFailureThrows) {
  const size_t huge = ~size_t{0} - 8;
  EXPECT_THROW(dispenso::detail::alignedMallocOrThrow(huge, 64), std::bad_alloc);
  EXPECT_THROW(dispenso::detail::alignedMallocOrThrow(huge), std::bad_alloc);
}
#endif // __cpp_exceptions
