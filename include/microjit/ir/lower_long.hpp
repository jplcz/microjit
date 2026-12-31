// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file lower_long.hpp
 * @brief Replaces `i64` by pairs of `i32`, for targets with 32-bit registers.
 *
 * Each value, parameter, argument and result of type `i64` becomes two of type `i32`, the lower half first. Symbols
 * and regions keep their numbers. Code generators for such targets do this themselves; they know from the module as it
 * was which halves belong together where C++ calls or is called.
 *
 * - Division calls an internal function of the name `microjit.udivrem64` or `microjit.sdivrem64`, which is added if it
 *   is needed. So nothing has to be linked.
 * - A load or store becomes two, that at the lower address first. Together they are not atomic, not even if `volatile`.
 * - `ptradd` uses only the lower half of an index, which is all that counts where addresses have 32 bits.
 * - An access with a slow block becomes a branch, to a copy of what the slow block does.
 */

#include <microjit/detail/compat.hpp>
#include <microjit/ir/builder.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/verifier.hpp>

#include <reloco/allocator.hpp>
#include <reloco/error.hpp>
#include <reloco/expected.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/optional.hpp>
#include <reloco/span.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>
#include <utility>

namespace microjit::ir {

struct lowering_options {
  bool big_endian = false; ///< The byte order of the target, for accesses that do not say which they want.
};

/** @brief A module that does the same as @p m, whose functions must have passed `verify`, without `i64`. */
[[nodiscard]] MICROJIT_API reloco::expected<module, problem>
try_lower_long(const module &m, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND,
               const lowering_options &options = {}) noexcept;

#if MICROJIT_SHARED_PROVIDE_DEFINITIONS
#include "lower_long.ipp"
#endif

} // namespace microjit::ir
