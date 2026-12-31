/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

#pragma once

#include <type_traits>

namespace dispenso {
namespace detail {

// The result of invoking a decayed F with decayed Args (as std::async and std::thread do).
template <typename F, typename... Args>
using ResultOf = std::invoke_result_t<std::decay_t<F>, std::decay_t<Args>...>;

} // namespace detail
} // namespace dispenso
