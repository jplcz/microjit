// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file x86_64.hpp
 * @brief The code generator for x86-64, with the calling convention of System V (Linux, BSD, macOS and most kernels).
 *
 * It runs on any host and needs no system; see `placement.hpp` for running what it makes. The code keeps to general
 * registers, so it can be used in a kernel. It does not use the red zone, and jumps indirectly only to call externals.
 *
 * - An external and a `host` function have at most 2 results, in rax and rdx, as a C++ function that returns a struct
 *   of two 64-bit integers has. An `internal` one has at most 8.
 * - Arguments and results of `i8` and `i16` are extended with zeros. A C++ function should take them as unsigned types.
 * - `trap` is `ud2`.
 * - A `tail_call` cannot pass more arguments on the stack (all after the sixth) than its own function was given.
 */

#include <microjit/arch/x86_64/encoder.hpp>
#include <microjit/codegen/allocation.hpp>
#include <microjit/codegen/machine_code.hpp>
#include <microjit/codegen/selection.hpp>
#include <microjit/codegen/stack_areas.hpp>
#include <microjit/codegen/switching.hpp>
#include <microjit/detail/compat.hpp>
#include <microjit/ir/eval.hpp>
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

/** @brief The CPU the code is for, and what the code may use. By default, any x86-64 CPU. */
struct x86_64_options {
  bool popcnt = false;
  bool lzcnt = false;
  bool bmi1 = false;                    ///< For `tzcnt`.
  std::uint32_t most_frame = 1U << 15U; ///< Bytes of stack for one function, without its calls.
};

/**
 * @brief Generates code for all functions of @p m, each of which is verified first.
 *
 * `unsupported_operation` if a function needs more stack than allowed or breaks a rule above. The result does not refer
 * to @p m.
 */
[[nodiscard]] MICROJIT_API reloco::expected<machine_code, ir::problem>
try_compile_x86_64(const ir::module &m, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND,
                   const x86_64_options &options = {}) noexcept;

#if MICROJIT_SHARED_PROVIDE_DEFINITIONS
#include "x86_64.ipp"
#endif

} // namespace microjit::codegen
