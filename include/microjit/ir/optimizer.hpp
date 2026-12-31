// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file optimizer.hpp
 * @brief Makes functions do the same with less, for any target (docs/ir-design.md, section 13).
 *
 * It computes what is known already, computes nothing twice, and leaves out what nothing uses:
 *
 * - constants, identities (`x + 0`) and cheaper forms (`x * 8` is a shift);
 * - values, comparisons and pure calls that were computed before on every way here, and conditions already tested;
 * - loads of what is known to be in memory, stores of it, and stores that are overwritten before anything reads them.
 *   Regions, and offsets from the same pointer, tell what a store may change;
 * - in loops, what gives the same each time around, which is done before the loop;
 * - loads and stores in loops, if the region is private. Its cells are values there, and are stored where the loop is
 *   left and where a slow block or the exit block of a guard may see them. These blocks are copied for that.
 * - branches that are decided, blocks that nothing leads to, and block parameters that are always the same.
 *
 * What a program can see stays the same: volatile accesses, accesses with a slow block, and calls that are not pure are
 * done as often as before and in the same order, and at each exit, call and slow block the memory is as it was. Other
 * loads may be left out, so a program cannot count on one to fault.
 *
 * It works in rounds, since one improvement makes others possible. Each takes a time nearly linear in the size of the
 * function, or somewhat more if thousands of loops are nested, and nothing recurses.
 *
 * @code
 * ir::module m = ...;
 * auto done = ir::try_optimize(m, arena);
 * auto code = codegen::try_compile_x86_64(m, arena);
 * @endcode
 */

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

namespace microjit::ir {

struct optimizer_options {
  std::uint32_t rounds = 4;      ///< At most this many, before and after each pass over the loops. It stops earlier
                                 ///< when a round finds nothing.
  std::uint32_t loop_passes = 2; ///< 0 leaves loops as they are, which may give smaller code.
};

/**
 * @brief Optimizes the function @p which of @p m, which is verified first. Working memory comes from @p alloc.
 *
 * Handles of its blocks and values are not valid afterwards; those of regions and symbols are. If this fails, the
 * function is as it was.
 */
[[nodiscard]] MICROJIT_API reloco::expected<void, problem>
try_optimize(module &m, symbol which, reloco::allocator_ref alloc, const optimizer_options &options = {}) noexcept;

/** @brief Optimizes all functions of @p m. If one fails, those before it have been optimized already. */
[[nodiscard]] MICROJIT_API reloco::expected<void, problem> try_optimize(module &m, reloco::allocator_ref alloc,
                                                                        const optimizer_options &options = {}) noexcept;

#if MICROJIT_SHARED_PROVIDE_DEFINITIONS
#include "optimizer_loops.ipp"
// Uses the one above.
#include "optimizer.ipp"
#endif

} // namespace microjit::ir
