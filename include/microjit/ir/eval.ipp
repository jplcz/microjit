// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file eval.ipp
 * @brief Out-of-line bodies for `eval.hpp`, which includes this inside `namespace microjit::ir`.
 *
 * Only unsigned arithmetic, which wraps: signed overflow would be undefined, and trap in reloco's builds.
 */

namespace detail {

[[nodiscard]] constexpr std::uint64_t int_mask(type t) noexcept {
  return reloco::low_bits<std::uint64_t>(integer_bits(t));
}
[[nodiscard]] constexpr std::uint64_t int_sign(type t) noexcept { return std::uint64_t{1} << (integer_bits(t) - 1U); }

/** @brief Moves the signed order onto the unsigned one: a < b as signed values if this holds for the results. */
[[nodiscard]] constexpr std::uint64_t signed_order(type t, std::uint64_t a) noexcept { return a ^ int_sign(t); }

/** @brief The upper 64 bits of a 128-bit product, without a 128-bit type (32-bit targets have none). */
[[nodiscard]] constexpr std::uint64_t multiply_high(std::uint64_t a, std::uint64_t b) noexcept {
  constexpr std::uint64_t low = 0xFFFFFFFFU;
  const std::uint64_t low_low = (a & low) * (b & low);
  const std::uint64_t high_low = (a >> 32U) * (b & low) + (low_low >> 32U);
  const std::uint64_t low_high = (a & low) * (b >> 32U) + (high_low & low);
  return (a >> 32U) * (b >> 32U) + (high_low >> 32U) + (low_high >> 32U);
}

struct quotient_and_remainder {
  std::uint64_t quotient = 0;
  std::uint64_t remainder = 0;
};

/** @brief a / b and a % b for b != 0. A 32-bit kernel has no helper for 64-bit division, so none is called there. */
[[nodiscard]] constexpr quotient_and_remainder divide(std::uint64_t a, std::uint64_t b) noexcept {
  if constexpr (sizeof(void *) >= sizeof(std::uint64_t)) {
    return {a / b, a % b};
  }
  if (((a | b) >> 32U) == 0U) {
    const auto small_a = static_cast<std::uint32_t>(a);
    const auto small_b = static_cast<std::uint32_t>(b);
    return {small_a / small_b, small_a % small_b};
  }
  quotient_and_remainder r;
  for (unsigned bit = 64; bit-- > 0U;) {
    const bool carry = (r.remainder >> 63U) != 0U; // the remainder can need 65 bits for a moment
    r.remainder = (r.remainder << 1U) | ((a >> bit) & 1U);
    if (carry || r.remainder >= b) {
      r.remainder -= b;
      r.quotient |= std::uint64_t{1} << bit;
    }
  }
  return r;
}

/** @brief a / b or a % b for b != 0, from magnitudes and signs. The least value by -1 needs no special case. */
[[nodiscard]] constexpr std::uint64_t divide_signed(type t, std::uint64_t a, std::uint64_t b, bool remainder) noexcept {
  const std::uint64_t mask = int_mask(t);
  const bool a_negative = (a & int_sign(t)) != 0U;
  const bool b_negative = (b & int_sign(t)) != 0U;
  const std::uint64_t dividend = a_negative ? (0U - a) & mask : a;
  const std::uint64_t divisor = b_negative ? (0U - b) & mask : b;
  const std::uint64_t magnitude = remainder ? divide(dividend, divisor).remainder : divide(dividend, divisor).quotient;
  const bool negative = remainder ? a_negative : a_negative != b_negative;
  return negative ? 0U - magnitude : magnitude;
}

} // namespace detail

MICROJIT_API std::uint64_t eval(int_op op, type t, std::uint64_t a, std::uint64_t b) noexcept {
  const unsigned bits = integer_bits(t);
  const std::uint64_t mask = detail::int_mask(t);
  a &= mask;
  b &= mask;
  const unsigned amount = static_cast<unsigned>(b) & (bits - 1U); // the width is a power of two
  const bool negative = (a & detail::int_sign(t)) != 0U;
  const bool signed_less = detail::signed_order(t, a) < detail::signed_order(t, b);
  std::uint64_t r = 0;
  switch (op) {
  case int_op::add:
    r = a + b;
    break;
  case int_op::sub:
    r = a - b;
    break;
  case int_op::mul:
    r = a * b;
    break;
  case int_op::umulh:
    r = bits == 64U ? detail::multiply_high(a, b) : (a * b) >> bits;
    break;
  case int_op::smulh:
    // As signed numbers, a and b are 2^bits less when their sign bit is set.
    r = eval(int_op::umulh, t, a, b);
    r -= negative ? b : 0U;
    r -= (b & detail::int_sign(t)) != 0U ? a : 0U;
    break;
  case int_op::udiv:
    r = b == 0U ? mask : detail::divide(a, b).quotient;
    break;
  case int_op::sdiv:
    r = b == 0U ? mask : detail::divide_signed(t, a, b, false);
    break;
  case int_op::urem:
    r = b == 0U ? a : detail::divide(a, b).remainder;
    break;
  case int_op::srem:
    r = b == 0U ? a : detail::divide_signed(t, a, b, true);
    break;
  case int_op::and_:
    r = a & b;
    break;
  case int_op::or_:
    r = a | b;
    break;
  case int_op::xor_:
    r = a ^ b;
    break;
  case int_op::shl:
    r = a << amount;
    break;
  case int_op::lshr:
    r = a >> amount;
    break;
  case int_op::ashr:
    // The sign goes into the bits that the shift frees.
    r = (a >> amount) | (negative ? mask & ~(mask >> amount) : 0U);
    break;
  case int_op::rotl:
    r = amount == 0U ? a : (a << amount) | (a >> (bits - amount));
    break;
  case int_op::rotr:
    r = amount == 0U ? a : (a >> amount) | (a << (bits - amount));
    break;
  case int_op::umin:
    r = a < b ? a : b;
    break;
  case int_op::umax:
    r = a < b ? b : a;
    break;
  case int_op::smin:
    r = signed_less ? a : b;
    break;
  case int_op::smax:
    r = signed_less ? b : a;
    break;
  }
  return r & mask;
}

MICROJIT_API std::uint64_t eval(int_unary_op op, type t, std::uint64_t a) noexcept {
  const unsigned bits = integer_bits(t);
  const std::uint64_t mask = detail::int_mask(t);
  a &= mask;
  std::uint64_t r = 0;
  switch (op) {
  case int_unary_op::neg:
    r = 0U - a;
    break;
  case int_unary_op::not_:
    r = ~a;
    break;
  case int_unary_op::clz:
    r = reloco::leading_zeros(a) - (64U - bits);
    break;
  case int_unary_op::ctz:
    r = a == 0U ? bits : reloco::trailing_zeros(a);
    break;
  case int_unary_op::popcnt:
    r = reloco::count_ones(a);
    break;
  case int_unary_op::bswap:
    RELOCO_ASSERT(bits >= 16U, "eval: bswap needs at least i16");
    r = reloco::swap_bytes(a) >> (64U - bits);
    break;
  }
  return r & mask;
}

MICROJIT_API bool eval(int_cond cond, type t, std::uint64_t a, std::uint64_t b) noexcept {
  a &= detail::int_mask(t);
  b &= detail::int_mask(t);
  const std::uint64_t sa = detail::signed_order(t, a);
  const std::uint64_t sb = detail::signed_order(t, b);
  switch (cond) {
  case int_cond::eq:
    return a == b;
  case int_cond::ne:
    return a != b;
  case int_cond::ult:
    return a < b;
  case int_cond::ule:
    return a <= b;
  case int_cond::ugt:
    return a > b;
  case int_cond::uge:
    return a >= b;
  case int_cond::slt:
    return sa < sb;
  case int_cond::sle:
    return sa <= sb;
  case int_cond::sgt:
    return sa > sb;
  case int_cond::sge:
    return sa >= sb;
  }
  return false;
}

MICROJIT_API int_with_flag eval(overflow_op op, type t, std::uint64_t a, std::uint64_t b) noexcept {
  const std::uint64_t sign = detail::int_sign(t);
  switch (op) {
  case overflow_op::sadd: {
    const std::uint64_t r = eval(int_op::add, t, a, b);
    return {r, ((a ^ r) & (b ^ r) & sign) != 0U}; // both operands have the sign that the sum does not
  }
  case overflow_op::ssub: {
    const std::uint64_t r = eval(int_op::sub, t, a, b);
    return {r, ((a ^ b) & (a ^ r) & sign) != 0U};
  }
  case overflow_op::smul: {
    // It fits if the upper half only repeats the sign of the lower one.
    const std::uint64_t r = eval(int_op::mul, t, a, b);
    return {r, eval(int_op::smulh, t, a, b) != ((r & sign) != 0U ? detail::int_mask(t) : 0U)};
  }
  case overflow_op::umul:
    return {eval(int_op::mul, t, a, b), eval(int_op::umulh, t, a, b) != 0U};
  }
  return {};
}

MICROJIT_API int_with_flag eval_add_carry(type t, std::uint64_t a, std::uint64_t b, bool carry) noexcept {
  a &= detail::int_mask(t);
  const std::uint64_t partial = eval(int_op::add, t, a, b);
  const std::uint64_t sum = eval(int_op::add, t, partial, carry ? 1U : 0U);
  return {sum, partial < a || sum < partial};
}

MICROJIT_API int_with_flag eval_sub_borrow(type t, std::uint64_t a, std::uint64_t b, bool borrow) noexcept {
  a &= detail::int_mask(t);
  b &= detail::int_mask(t);
  const std::uint64_t partial = eval(int_op::sub, t, a, b);
  const std::uint64_t in = borrow ? 1U : 0U;
  return {eval(int_op::sub, t, partial, in), a < b || partial < in};
}

MICROJIT_API std::uint64_t eval_zext(type from, type to, std::uint64_t a) noexcept {
  return a & detail::int_mask(from) & detail::int_mask(to);
}

MICROJIT_API std::uint64_t eval_sext(type from, type to, std::uint64_t a) noexcept {
  a &= detail::int_mask(from);
  const std::uint64_t extended = (a & detail::int_sign(from)) != 0U ? a | ~detail::int_mask(from) : a;
  return extended & detail::int_mask(to);
}
