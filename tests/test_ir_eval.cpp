// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <microjit/ir/eval.hpp>
#include <microjit/ir/type.hpp>

#include <gtest/gtest.h>

#include <cstdint>
#include <random>

namespace {

using namespace microjit::ir;

// Numbers of twice the widest type that is compared: 32-bit targets have no 128-bit integers and skip i64.
#if defined(__SIZEOF_INT128__)
__extension__ using wide = __int128;
__extension__ using uwide = unsigned __int128;
constexpr unsigned widest = 64;
#else
using wide = std::int64_t;
using uwide = std::uint64_t;
constexpr unsigned widest = 32;
#endif

/// The operations done naively in twice the width, independently of `eval`.
struct model {
  type t;
  unsigned bits;
  uwide modulus;
  uwide ua, ub;
  wide sa, sb;

  model(type type_of, std::uint64_t a, std::uint64_t b)
      : t(type_of), bits(integer_bits(type_of)), modulus(uwide{1} << bits), ua(a), ub(b), sa(as_signed(a)),
        sb(as_signed(b)) {}

  [[nodiscard]] wide as_signed(uwide v) const {
    return v >= modulus / 2U ? static_cast<wide>(v) - static_cast<wide>(modulus) : static_cast<wide>(v);
  }
  [[nodiscard]] std::uint64_t wrap(wide v) const { return static_cast<std::uint64_t>(static_cast<uwide>(v) % modulus); }
  [[nodiscard]] std::uint64_t wrap_unsigned(uwide v) const { return static_cast<std::uint64_t>(v % modulus); }
  [[nodiscard]] bool fits(wide v) const {
    return v >= -static_cast<wide>(modulus / 2U) && v < static_cast<wide>(modulus / 2U);
  }

  void check() const {
    const auto a = static_cast<std::uint64_t>(ua);
    const auto b = static_cast<std::uint64_t>(ub);
    SCOPED_TRACE(::testing::Message() << "i" << bits << " a=" << a << " b=" << b);
    const auto is = [&](int_op op, std::uint64_t expected) {
      EXPECT_EQ(eval(op, t, a, b), expected) << "operation " << static_cast<int>(op);
    };
    is(int_op::add, wrap_unsigned(ua + ub));
    is(int_op::sub, wrap(sa - sb));
    is(int_op::mul, wrap_unsigned(ua * ub));
    is(int_op::umulh, static_cast<std::uint64_t>((ua * ub) / modulus));
    const wide product = sa * sb;
    is(int_op::smulh, wrap((product - static_cast<wide>(wrap(product))) / static_cast<wide>(modulus)));
    is(int_op::udiv, ub == 0U ? wrap(-1) : wrap_unsigned(ua / ub));
    is(int_op::urem, ub == 0U ? a : wrap_unsigned(ua % ub));
    is(int_op::sdiv, sb == 0 ? wrap(-1) : wrap(sa / sb));
    is(int_op::srem, sb == 0 ? a : wrap(sa % sb));
    is(int_op::and_, a & b);
    is(int_op::or_, a | b);
    is(int_op::xor_, a ^ b);
    const auto power = uwide{1} << static_cast<unsigned>(ub % bits);
    is(int_op::shl, wrap_unsigned(ua * power));
    is(int_op::lshr, wrap_unsigned(ua / power));
    // Division rounds to zero, an arithmetic shift down.
    const auto divisor = static_cast<wide>(power);
    is(int_op::ashr, wrap(sa >= 0 ? sa / divisor : -((-sa + divisor - 1) / divisor)));
    is(int_op::rotl, wrap_unsigned(ua * power + (ua * power) / modulus));
    is(int_op::rotr, wrap_unsigned(ua / power + (ua % power) * (modulus / power)));
    is(int_op::umin, ua < ub ? a : b);
    is(int_op::umax, ua > ub ? a : b);
    is(int_op::smin, sa < sb ? a : b);
    is(int_op::smax, sa > sb ? a : b);

    EXPECT_EQ(eval(int_cond::eq, t, a, b), ua == ub);
    EXPECT_EQ(eval(int_cond::ne, t, a, b), ua != ub);
    EXPECT_EQ(eval(int_cond::ult, t, a, b), ua < ub);
    EXPECT_EQ(eval(int_cond::ule, t, a, b), ua <= ub);
    EXPECT_EQ(eval(int_cond::ugt, t, a, b), ua > ub);
    EXPECT_EQ(eval(int_cond::uge, t, a, b), ua >= ub);
    EXPECT_EQ(eval(int_cond::slt, t, a, b), sa < sb);
    EXPECT_EQ(eval(int_cond::sle, t, a, b), sa <= sb);
    EXPECT_EQ(eval(int_cond::sgt, t, a, b), sa > sb);
    EXPECT_EQ(eval(int_cond::sge, t, a, b), sa >= sb);

    const auto flagged = [&](int_with_flag got, std::uint64_t value, bool flag) {
      EXPECT_EQ(got.value, value);
      EXPECT_EQ(got.flag, flag);
    };
    flagged(eval(overflow_op::sadd, t, a, b), wrap(sa + sb), !fits(sa + sb));
    flagged(eval(overflow_op::ssub, t, a, b), wrap(sa - sb), !fits(sa - sb));
    flagged(eval(overflow_op::smul, t, a, b), wrap(product), !fits(product));
    flagged(eval(overflow_op::umul, t, a, b), wrap_unsigned(ua * ub), ua * ub >= modulus);
    for (const unsigned in : {0U, 1U}) {
      flagged(eval_add_carry(t, a, b, in != 0U), wrap_unsigned(ua + ub + in), ua + ub + in >= modulus);
      flagged(eval_sub_borrow(t, a, b, in != 0U), wrap(static_cast<wide>(ua) - static_cast<wide>(ub + in)),
              ua < ub + in);
    }
  }
};

class IrEval : public ::testing::Test {};

TEST_F(IrEval, SmallTypesExhaustively) {
  for (std::uint64_t a = 0; a < 2U; ++a) {
    for (std::uint64_t b = 0; b < 2U; ++b) {
      model(type::i1, a, b).check();
    }
  }
  for (std::uint64_t a = 0; a < 256U && !HasFailure(); ++a) {
    for (std::uint64_t b = 0; b < 256U; ++b) {
      model(type::i8, a, b).check();
    }
  }
}

TEST_F(IrEval, WideTypesOnEdgesAndRandomValues) {
  std::mt19937_64 random(1);
  for (const type t : {type::i16, type::i32, type::i64}) {
    const unsigned bits = integer_bits(t);
    if (bits > widest) {
      continue;
    }
    const std::uint64_t mask = ~std::uint64_t{0} >> (64U - bits);
    const auto pick = [&]() -> std::uint64_t {
      const std::uint64_t r = random();
      const std::uint64_t near = (r >> 8U) % 5U - 2U; // -2 to 2
      switch (r % 4U) {
      case 0:
        return near & mask;
      case 1: // around the least and the greatest signed value
        return ((std::uint64_t{1} << (bits - 1U)) + near) & mask;
      case 2: // of any size
        return (random() & mask) >> ((r >> 8U) % bits);
      default:
        return random() & mask;
      }
    };
    for (int i = 0; i < 20000 && !HasFailure(); ++i) {
      const std::uint64_t a = pick();
      model(t, a, pick()).check();
    }
  }
}

TEST_F(IrEval, DivisionNeverTraps) {
  constexpr std::uint64_t least = std::uint64_t{1} << 63U;
  constexpr std::uint64_t ones = ~std::uint64_t{0};
  EXPECT_EQ(eval(int_op::sdiv, type::i64, 7, 0), ones);
  EXPECT_EQ(eval(int_op::srem, type::i64, 7, 0), 7U);
  EXPECT_EQ(eval(int_op::udiv, type::i64, 7, 0), ones);
  EXPECT_EQ(eval(int_op::urem, type::i64, 7, 0), 7U);
  EXPECT_EQ(eval(int_op::sdiv, type::i64, least, ones), least);
  EXPECT_EQ(eval(int_op::srem, type::i64, least, ones), 0U);
}

// The model skips i64 on 32-bit targets, where the division is microjit's own.
TEST_F(IrEval, Division64) {
  std::mt19937_64 random(2);
  for (int i = 0; i < 20000 && !HasFailure(); ++i) {
    const std::uint64_t a = random() >> (random() % 64U);
    const std::uint64_t b = (random() >> (random() % 64U)) | 1U;
    EXPECT_EQ(eval(int_op::udiv, type::i64, a, b), a / b) << a << " / " << b;
    EXPECT_EQ(eval(int_op::urem, type::i64, a, b), a % b) << a << " % " << b;
  }
}

TEST_F(IrEval, UpperHalfOf64BitProducts) {
  constexpr std::uint64_t ones = ~std::uint64_t{0};
  EXPECT_EQ(eval(int_op::umulh, type::i64, ones, ones), ones - 1U);
  EXPECT_EQ(eval(int_op::smulh, type::i64, ones, ones), 0U); // -1 * -1
  EXPECT_EQ(eval(int_op::smulh, type::i64, ones, 1), ones);  // -1 * 1
}

TEST_F(IrEval, Unary) {
  EXPECT_EQ(eval(int_unary_op::neg, type::i8, 1), 0xFFU);
  EXPECT_EQ(eval(int_unary_op::not_, type::i1, 1), 0U);
  EXPECT_EQ(eval(int_unary_op::clz, type::i16, 1), 15U);
  EXPECT_EQ(eval(int_unary_op::clz, type::i32, 0), 32U);
  EXPECT_EQ(eval(int_unary_op::ctz, type::i32, 0), 32U);
  EXPECT_EQ(eval(int_unary_op::ctz, type::i64, 8), 3U);
  EXPECT_EQ(eval(int_unary_op::popcnt, type::i8, 0xFFF), 8U);
  EXPECT_EQ(eval(int_unary_op::bswap, type::i16, 0x1234), 0x3412U);
  EXPECT_EQ(eval(int_unary_op::bswap, type::i32, 0x12345678), 0x78563412U);
}

TEST_F(IrEval, Conversions) {
  EXPECT_EQ(eval_sext(type::i8, type::i32, 0x80), 0xFFFFFF80U);
  EXPECT_EQ(eval_sext(type::i1, type::i64, 1), ~std::uint64_t{0});
  EXPECT_EQ(eval_zext(type::i8, type::i32, 0x1FF), 0xFFU);
  EXPECT_EQ(eval_zext(type::i32, type::i8, 0x1FF), 0xFFU); // trunc
}

TEST_F(IrEval, IgnoresWhatIsAboveTheOperands) {
  EXPECT_EQ(eval(int_op::udiv, type::i8, 0xAB10, 0xCD02), 8U);
  EXPECT_TRUE(eval(int_cond::slt, type::i8, 0x1FF, 0x100)); // -1 < 0
  EXPECT_TRUE(eval(overflow_op::sadd, type::i8, 0xAB7F, 0xCD01).flag);
}

} // namespace
