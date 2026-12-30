// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file eval.hpp
 * @brief The meaning of the integer operations: each one, done on numbers (docs/ir-design.md, section 5).
 *
 * This is the only definition of what the operations give. The constant folder, the reference interpreter and an
 * emulator's own interpreter use it, and code generators are tested against it. Every operation has a result for every
 * operand: nothing traps and nothing is undefined.
 *
 * A value of type `iN` is held in the low N bits of a `std::uint64_t`. Operands may have anything above them; results
 * have zeros.
 *
 * @code
 * eval(int_op::sdiv, type::i32, 7, 0);       // 0xffffffff: -1, as on RISC-V
 * eval(int_op::shl, type::i32, 1, 33);       // 2: the amount is taken modulo 32
 * eval(overflow_op::sadd, type::i8, 0x7f, 1); // {0x80, true}
 * eval_sext(type::i8, type::i32, 0x80);      // 0xffffff80
 * @endcode
 */

#include <microjit/detail/compat.hpp>
#include <microjit/ir/type.hpp>

#include <reloco/bit_ops.hpp>
#include <reloco/detail/assert.hpp>

#include <cstdint>

namespace microjit::ir {

/** @brief Integer operations with two operands and one result, all of the same type. */
enum class int_op : std::uint8_t {
  add,
  sub,
  mul,
  umulh, ///< The upper half of the unsigned product.
  smulh, ///< The upper half of the signed product.
  udiv,  ///< By 0: all ones.
  sdiv,  ///< By 0: -1. The least value by -1: the least value.
  urem,  ///< By 0: the dividend.
  srem,  ///< By 0: the dividend. The least value by -1: 0.
  and_,
  or_,
  xor_,
  shl, ///< The amount of shifts and rotations is taken modulo the width.
  lshr,
  ashr,
  rotl,
  rotr,
  umin,
  umax,
  smin,
  smax,
};

/** @brief Integer operations with one operand. */
enum class int_unary_op : std::uint8_t {
  neg,
  not_,
  clz, ///< Of 0: the width.
  ctz, ///< Of 0: the width.
  popcnt,
  bswap, ///< At least `i16`.
};

/** @brief Conditions of `icmp`. */
enum class int_cond : std::uint8_t { eq, ne, ult, ule, ugt, uge, slt, sle, sgt, sge };

/** @brief Operations that also tell whether the exact result did not fit. */
enum class overflow_op : std::uint8_t { sadd, ssub, smul, umul };

/** @brief A result with a carry, borrow or overflow. */
struct int_with_flag {
  std::uint64_t value = 0;
  bool flag = false;
};

[[nodiscard]] MICROJIT_API std::uint64_t eval(int_op op, type t, std::uint64_t a, std::uint64_t b) noexcept;
[[nodiscard]] MICROJIT_API std::uint64_t eval(int_unary_op op, type t, std::uint64_t a) noexcept;
[[nodiscard]] MICROJIT_API bool eval(int_cond cond, type t, std::uint64_t a, std::uint64_t b) noexcept;
[[nodiscard]] MICROJIT_API int_with_flag eval(overflow_op op, type t, std::uint64_t a, std::uint64_t b) noexcept;

/** @brief `add_carry`: a + b + carry. */
[[nodiscard]] MICROJIT_API int_with_flag eval_add_carry(type t, std::uint64_t a, std::uint64_t b, bool carry) noexcept;
/** @brief `sub_borrow`: a - b - borrow. */
[[nodiscard]] MICROJIT_API int_with_flag eval_sub_borrow(type t, std::uint64_t a, std::uint64_t b,
                                                         bool borrow) noexcept;

/** @brief `zext` and `trunc`: the value of type @p from as one of type @p to. */
[[nodiscard]] MICROJIT_API std::uint64_t eval_zext(type from, type to, std::uint64_t a) noexcept;
/** @brief `sext`: the same with the sign of @p from. */
[[nodiscard]] MICROJIT_API std::uint64_t eval_sext(type from, type to, std::uint64_t a) noexcept;

#if MICROJIT_SHARED_PROVIDE_DEFINITIONS
#include "eval.ipp"
#endif

} // namespace microjit::ir
