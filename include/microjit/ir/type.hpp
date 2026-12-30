// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file type.hpp
 * @brief The types of IR values (docs/ir-design.md, section 4). Integers have no sign: the operation decides.
 */

#include <microjit/detail/compat.hpp>

#include <reloco/detail/assert.hpp>
#include <reloco/string_view.hpp>

#include <cstdint>

namespace microjit::ir {

enum class type : std::uint8_t {
  i1, ///< A truth value.
  i8,
  i16,
  i32,
  i64,
  f32,
  f64,
  ptr, ///< An address of the machine the code runs on (`arch::pointer_size`), never a guest address.
};

[[nodiscard]] constexpr bool is_integer(type t) noexcept { return t <= type::i64; }
[[nodiscard]] constexpr bool is_float(type t) noexcept { return t == type::f32 || t == type::f64; }

/** @brief Bits in a value of the integer type @p t. */
[[nodiscard]] constexpr unsigned integer_bits(type t) noexcept {
  RELOCO_ASSERT(is_integer(t), "integer_bits: not an integer type");
  switch (t) {
  case type::i1:
    return 1;
  case type::i8:
    return 8;
  case type::i16:
    return 16;
  case type::i32:
    return 32;
  default:
    return 64;
  }
}

/** @brief The type as the text format writes it (`"i32"`). */
[[nodiscard]] MICROJIT_API reloco::string_view type_name(type t) noexcept;

#if MICROJIT_SHARED_PROVIDE_DEFINITIONS
#include "type.ipp"
#endif

} // namespace microjit::ir
