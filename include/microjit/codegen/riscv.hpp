// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file riscv.hpp
 * @brief The code generators for RISC-V with 64 and 32 bits, from RV64IM and RV32IM on, with the standard calling
 * conventions for integers (LP64 and ILP32).
 *
 * It runs on any host and needs no system; see `placement.hpp` for running what it makes. The code keeps to general
 * registers, so it can be used in a kernel. It jumps indirectly only to call externals. A function that calls others
 * has a frame record.
 *
 * - An external and a `host` function have at most 2 results, in a0 and a1, as a C++ function that returns a struct
 *   of two 64-bit integers has. An `internal` one has at most 8.
 * - With 32 bits, `i64` becomes pairs of `i32`; see `ir/lower_long.hpp`. If such a function has more than one result,
 *   they are the members of a struct that it returns, each of them a `std::uint32_t`, or `std::uint64_t` for an `i64`.
 *   There may be any number of them. An `internal` function has at most 8 words of results.
 * - Arguments and results of `i8` and `i16` are extended with zeros. A C++ function should take them as unsigned types.
 * - `trap` is `unimp`.
 * - A `tail_call` cannot pass more arguments on the stack (all after the eighth) than its own function was given.
 * - An access that is not `aligned` is one instruction all the same, so the CPU, or what runs below, has to do such
 *   accesses. CPUs for the application profiles do.
 */

#include <microjit/arch/riscv/encoder.hpp>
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

/** @brief The CPU the code is for. By default, any with I, M and A. RVA22 and later have Zba and Zbb, RVA23 has all. */
struct riscv_options {
  bool a = true;                        ///< Atomic accesses, which are refused without it.
  bool zba = false;                     ///< Shifted sums.
  bool zbb = false;                     ///< Rotation, counting bits, minimum and maximum.
  bool zicond = false;                  ///< `select` without a branch.
  std::uint32_t most_frame = 1U << 15U; ///< Bytes of stack for one function, without its calls.
};

/**
 * @brief Generates code for all functions of @p m, each of which is verified first.
 *
 * `unsupported_operation` if a function needs more stack than allowed or breaks a rule above, and `out_of_range` if one
 * is too long for its jumps. The result does not refer to @p m.
 */
[[nodiscard]] MICROJIT_API reloco::expected<machine_code, ir::problem>
try_compile_riscv64(const ir::module &m, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND,
                    const riscv_options &options = {}) noexcept;
/** @brief The same for RISC-V with 32 bits. */
[[nodiscard]] MICROJIT_API reloco::expected<machine_code, ir::problem>
try_compile_riscv32(const ir::module &m, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND,
                    const riscv_options &options = {}) noexcept;

#if MICROJIT_SHARED_PROVIDE_DEFINITIONS
#include "riscv.ipp"
#endif

} // namespace microjit::codegen
