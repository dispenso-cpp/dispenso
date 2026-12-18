/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

// detail::alignedMallocOrThrow and detail::AlignedAllocator.

#include <dispenso/util.h>

#include <cstdint>
#include <deque>
#include <new>
#include <vector>

#include <gtest/gtest.h>

#if defined(__cpp_exceptions)
TEST(Util, AlignedMallocOrThrowFailureThrows) {
  const size_t huge = ~size_t{0} - 8;
  EXPECT_THROW(dispenso::detail::alignedMallocOrThrow(huge, 64), std::bad_alloc);
  EXPECT_THROW(dispenso::detail::alignedMallocOrThrow(huge), std::bad_alloc);
  void* ptr = dispenso::detail::alignedMallocOrThrow(256, 128);
  ASSERT_NE(ptr, nullptr);
  EXPECT_EQ(reinterpret_cast<uintptr_t>(ptr) % 128, 0u);
  dispenso::detail::alignedFree(ptr);
}
#endif // __cpp_exceptions

TEST(Util, AlignedAllocatorAlignsOverAlignedElements) {
  using Elt = dispenso::CacheAligned<uint32_t>;
  static_assert(alignof(Elt) == dispenso::kCacheLineSize, "CacheAligned should be over-aligned");

  std::vector<Elt, dispenso::detail::AlignedAllocator<Elt>> vec;
  std::deque<Elt, dispenso::detail::AlignedAllocator<Elt>> deq;
  for (uint32_t i = 0; i < 100; ++i) {
    vec.emplace_back(i);
    deq.emplace_back(i);
  }
  for (uint32_t i = 0; i < 100; ++i) {
    EXPECT_EQ(reinterpret_cast<uintptr_t>(&vec[i]) % alignof(Elt), 0u);
    EXPECT_EQ(reinterpret_cast<uintptr_t>(&deq[i]) % alignof(Elt), 0u);
    EXPECT_EQ(static_cast<uint32_t>(vec[i]), i);
    EXPECT_EQ(static_cast<uint32_t>(deq[i]), i);
  }
}
