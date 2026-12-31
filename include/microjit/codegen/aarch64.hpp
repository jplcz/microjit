// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file aarch64.hpp
 * @brief The code generator for AArch64, from Armv8.0-A on, with the calling convention of Arm (Linux, BSD and most
 * kernels).
 *
 * It runs on any host and needs no system; see `placement.hpp` for running what it makes. The code keeps to general
 * registers, so it can be used in a kernel, and never uses x18, which some systems have a use of their own for. It
 * jumps indirectly only to call externals. A function that calls others has a frame record.
 *
 * - An external and a `host` function have at most 2 results, in x0 and x1, as a C++ function that returns a struct
 *   of two 64-bit integers has. An `internal` one has at most 8.
 * - Arguments and results of `i8` and `i16` are extended with zeros. A C++ function should take them as unsigned types.
 * - Every argument on the stack takes 8 bytes. On Apple's systems C++ packs those of fewer than 64 bits, so there they
 *   should be among the first 8.
 * - `trap` is `brk #0`.
 * - A `tail_call` cannot pass more arguments on the stack (all after the eighth) than its own function was given.
 */

#include <microjit/arch/aarch64/encoder.hpp>
#include <microjit/codegen/allocation.hpp>
#include <microjit/codegen/generator.hpp>
#include <microjit/codegen/machine_code.hpp>
#include <microjit/codegen/selection.hpp>
#include <microjit/detail/compat.hpp>
#include <microjit/ir/eval.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/verifier.hpp>

#include <reloco/allocator.hpp>
#include <reloco/array.hpp>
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

struct aarch64_options {
  bool lse = false;                     ///< The atomic accesses of Armv8.1, instead of loops.
  std::uint32_t most_frame = 1U << 15U; ///< Bytes of stack for one function, without its calls.
};

/**
 * @brief Generates code for all functions of @p m, each of which is verified first.
 *
 * `unsupported_operation` if a function needs more stack than allowed or breaks a rule above, and `out_of_range` if one
 * is too long for its jumps. The result does not refer to @p m.
 */
[[nodiscard]] MICROJIT_API reloco::expected<machine_code, ir::problem>
try_compile_aarch64(const ir::module &m, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND,
                    const aarch64_options &options = {}) noexcept;

#if MICROJIT_SHARED_PROVIDE_DEFINITIONS
#include "aarch64.ipp"
#endif

} // namespace microjit::codegen
