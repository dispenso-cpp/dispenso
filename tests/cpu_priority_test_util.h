/*
 * Copyright (c) The dispenso Authors.
 *
 * SPDX-License-Identifier: MIT
 */

// Shared by the cpu_priority tests.

#pragma once

#include <thread>
#include <utility>

// Runs f on a thread of its own: a level sticks to the thread (and on Linux may not be raised
// again without privilege).
template <typename F>
void onNewThread(F&& f) {
  std::thread(std::forward<F>(f)).join();
}
