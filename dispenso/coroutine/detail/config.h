/*
 * Copyright (c) The dispenso Authors.
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

// 1 when the compiler supports C++20 coroutines, 0 otherwise. Internal, like the other
// DISPENSO_DETAIL_HAS_* macros.
#ifndef DISPENSO_DETAIL_HAS_COROUTINES
#if defined(__cpp_impl_coroutine) && __cpp_impl_coroutine >= 201902L
#define DISPENSO_DETAIL_HAS_COROUTINES 1
#else
#define DISPENSO_DETAIL_HAS_COROUTINES 0
#endif
#endif
