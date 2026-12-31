// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file thumb.hpp
 * @brief The code generator for Cortex-M from Armv7-M on (Thumb-2, little-endian).
 *
 * It runs on any host and needs no system; see `placement.hpp` for running what it makes. It uses no floating-point
 * registers. The code also runs on Armv7-A and later, if that has `udiv` and `sdiv`.
 *
 * - C++ calls `host` functions, and externals are called, as Arm's procedure call standard (AAPCS) has it for integers
 *   and pointers. An `i64` is in two registers of which the first has an even number, or at a multiple of 8 on the
 * stack.
 * - If such a function has more than one result, they are the members of a struct that it returns, each of them a
 *   `std::uint32_t`, or `std::uint64_t` for an `i64`.
 * - An `internal` function has at most 4 words of results.
 * - Arguments and results of `i8` and `i16` are extended with zeros. A C++ function should take them as unsigned types.
 * - `i64` becomes pairs of `i32`; see `ir/lower_long.hpp`.
 * - Accesses that are not aligned rely on the CPU for that, so it must not be set up to fault on them.
 * - Interrupts may come at any time: nothing below the stack pointer is used.
 * - `trap` is `udf #0`.
 * - A `tail_call` cannot pass more arguments on the stack than its own function was given.
 */

#include <microjit/arch/thumb/encoder.hpp>
#include <microjit/codegen/allocation.hpp>
#include <microjit/codegen/generator.hpp>
#include <microjit/codegen/machine_code.hpp>
#include <microjit/codegen/selection.hpp>
#include <microjit/detail/compat.hpp>
#include <microjit/ir/eval.hpp>
#include <microjit/ir/lower_long.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/verifier.hpp>

#include <reloco/allocator.hpp>
#include <reloco/array.hpp>
#include <reloco/bit_ops.hpp>
#include <reloco/error.hpp>
#include <reloco/expected.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/optional.hpp>
#include <reloco/span.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>
#include <utility>

namespace microjit::codegen {

struct thumb_options {
  std::uint32_t most_frame = 1024; ///< Bytes of stack for one function, without its calls. At most 3072.
};

/**
 * @brief Generates code for all functions of @p m, each of which is verified first.
 *
 * `unsupported_operation` if a function needs more stack than allowed or breaks a rule above, and `out_of_range` if one
 * is too long for its jumps. The result does not refer to @p m.
 */
[[nodiscard]] MICROJIT_API reloco::expected<machine_code, ir::problem>
try_compile_thumb(const ir::module &m, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND,
                  const thumb_options &options = {}) noexcept;

#if MICROJIT_SHARED_PROVIDE_DEFINITIONS
#include "thumb.ipp"
#endif

} // namespace microjit::codegen
