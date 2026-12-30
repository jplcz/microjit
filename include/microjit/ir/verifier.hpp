// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file verifier.hpp
 * @brief The rules of the IR (docs/ir-design.md, section 12).
 *
 * `check_instruction` has the rules that need one instruction only, and the builder applies it to everything it
 * appends. `verify` applies it to a whole function, and adds the rules about blocks and definitions.
 */

#include <microjit/detail/compat.hpp>
#include <microjit/ir/module.hpp>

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

namespace microjit::ir {

/** @brief Why a function was refused. */
struct problem {
  reloco::error code = reloco::error::invalid_argument;
  const char *RELOCO_STATIC_STR message = "";
  std::uint32_t block_index = handle<void>::none;
  std::uint32_t instruction_index = handle<void>::none; ///< None if it is about the block.
};

/** @brief What is wrong with @p in, whose operands are in @p f already; null if nothing is. */
[[nodiscard]] MICROJIT_API const char *RELOCO_STATIC_STR check_instruction(const module &m, const function &f,
                                                                           const instruction &in) noexcept;

/** @brief Checks all of @p f. Working memory comes from @p alloc; nothing recurses. */
[[nodiscard]] MICROJIT_API reloco::expected<void, problem> verify(const module &m, const function &f,
                                                                  reloco::allocator_ref alloc) noexcept;

#if MICROJIT_SHARED_PROVIDE_DEFINITIONS
#include "verifier.ipp"
#endif

} // namespace microjit::ir
