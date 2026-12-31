// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "program_runner.hpp"
#include "random_program.hpp"

#include <microjit/ir/eval.hpp>
#include <microjit/ir/interpreter.hpp>
#include <microjit/ir/lower_long.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/optimizer.hpp>
#include <microjit/ir/text.hpp>
#include <microjit/ir/type.hpp>

#include <reloco/default_allocator.hpp>
#include <reloco/error.hpp>
#include <reloco/span.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace microjit;
using numbers = std::vector<std::uint64_t>;

ir::module parsed(const std::string &text) {
  auto m = ir::parse(text, reloco::default_allocator());
  EXPECT_TRUE(m.has_value()) << m.error().line << ": " << m.error().message << "\n" << text;
  return std::move(m).value();
}

ir::module lowered(const ir::module &m, const ir::lowering_options &options = {}) {
  auto made = ir::try_lower_long(m, reloco::default_allocator(), options);
  EXPECT_TRUE(made.has_value()) << made.error().message;
  return std::move(made).value();
}

bool has_long(const ir::module &m) {
  for (const ir::function &f : m.functions()) {
    for (const ir::value_info &v : f.values()) {
      if (v.of == ir::type::i64) {
        return true;
      }
    }
  }
  return false;
}

/// Splits those of @p given that @p types says are long.
numbers split(const numbers &given, reloco::span<const ir::type> types) {
  numbers all;
  for (std::size_t i = 0; i < given.size(); ++i) {
    const bool is_long = types[i] == ir::type::i64;
    all.push_back(is_long ? given.at(i) & 0xFFFFFFFFU : given.at(i));
    if (is_long) {
      all.push_back(given.at(i) >> 32U);
    }
  }
  return all;
}

/// Calls a function of the module that @p before has become, with the arguments of the one that it was.
numbers call(const ir::module &before, const ir::module &m, const std::string &name, const numbers &a,
             ir::external_handler externals) {
  const ir::symbol callee = m.find(name).value();
  const ir::signature shape = before.symbols()[callee.index].shape;
  const numbers arguments = split(a, before.parameters(shape));
  numbers parts(m.symbols()[callee.index].shape.result_count);
  numbers addresses(m.symbols().size());
  for (const microjit_test::external_address &each : microjit_test::external_addresses()) {
    const auto found = m.find(each.name);
    if (found) {
      addresses.at(found.value().index) = each.at;
    }
  }
  const auto near = m.find("near");
  if (near) {
    addresses.at(near.value().index) = 64;
  }
  ir::interpreter run(m, externals, reloco::default_allocator());
  run.set_addresses(addresses);
  const auto end = run.try_call(callee, arguments, parts, 10000000);
  EXPECT_TRUE(end.has_value());
  EXPECT_EQ(end.value(), ir::outcome::returned);
  numbers results;
  std::size_t at = 0;
  for (const ir::type t : before.results(shape)) {
    std::uint64_t whole = parts.at(at++);
    if (t == ir::type::i64) {
      EXPECT_LE(whole, 0xFFFFFFFFU);
      whole |= parts.at(at++) << 32U;
    }
    results.push_back(whole);
  }
  return results;
}

numbers call(const ir::module &before, const ir::module &m, const std::string &name, const numbers &a) {
  auto nothing = [](ir::symbol, reloco::span<const std::uint64_t>, reloco::span<std::uint64_t>) {};
  return call(before, m, name, a, nothing);
}

class IrLowerLong : public ::testing::Test {};

const std::vector<std::string> binary{"add",  "sub",  "mul",  "umulh", "smulh", "udiv", "sdiv",
                                      "urem", "srem", "and",  "or",    "xor",   "shl",  "lshr",
                                      "ashr", "rotl", "rotr", "umin",  "umax",  "smin", "smax"};
const std::vector<std::string> unary{"neg", "not", "clz", "ctz", "popcnt", "bswap"};
const std::vector<std::string> conditions{"eq", "ne", "ult", "ule", "ugt", "uge", "slt", "sle", "sgt", "sge"};
const std::vector<std::string> overflows{"sadd_overflow", "ssub_overflow", "smul_overflow", "umul_overflow"};

const numbers edges{0,
                    1,
                    2,
                    31,
                    32,
                    33,
                    63,
                    64,
                    0x7FFFFFFFU,
                    0x80000000U,
                    0xFFFFFFFFU,
                    0x100000000U,
                    0x7FFFFFFFFFFFFFFFU,
                    0x8000000000000000U,
                    0xFFFFFFFF00000000U,
                    0xFFFFFFFFFFFFFFFEU,
                    0xFFFFFFFFFFFFFFFFU,
                    0x123456789ABCDEFU};

/// Each operation as a function of its own, against `eval`.
void check_operations(const ir::module &before, const ir::module &m, std::uint64_t a, std::uint64_t b) {
  constexpr ir::type t = ir::type::i64;
  for (std::size_t i = 0; i < binary.size(); ++i) {
    const std::uint64_t expected = ir::eval(static_cast<ir::int_op>(i), t, a, b);
    EXPECT_EQ(call(before, m, binary.at(i), {a, b}), numbers{expected}) << binary.at(i) << " " << a << ", " << b;
  }
  for (std::size_t i = 0; i < conditions.size(); ++i) {
    const std::uint64_t expected = ir::eval(static_cast<ir::int_cond>(i), t, a, b) ? 1U : 0U;
    EXPECT_EQ(call(before, m, conditions.at(i), {a, b}), numbers{expected})
        << conditions.at(i) << " " << a << ", " << b;
  }
  for (std::size_t i = 0; i < overflows.size(); ++i) {
    const ir::int_with_flag r = ir::eval(static_cast<ir::overflow_op>(i), t, a, b);
    const numbers expected{r.value, r.flag ? 1U : 0U};
    EXPECT_EQ(call(before, m, overflows.at(i), {a, b}), expected) << overflows.at(i) << " " << a << ", " << b;
  }
  for (const std::uint64_t c : {std::uint64_t{0}, std::uint64_t{1}}) {
    const std::uint64_t sum = ir::eval(ir::int_op::add, t, ir::eval(ir::int_op::add, t, a, b), c);
    const std::uint64_t difference = ir::eval(ir::int_op::sub, t, ir::eval(ir::int_op::sub, t, a, b), c);
    EXPECT_EQ(call(before, m, "adc", {a, b, c}), (numbers{sum, sum < a || (c == 1U && sum == a) ? 1U : 0U}));
    EXPECT_EQ(call(before, m, "sbb", {a, b, c}), (numbers{difference, a < b || (c == 1U && a == b) ? 1U : 0U}));
  }
}

ir::module operations() {
  const std::string two = "(%a: i64, %b: i64) -> ";
  std::string text = "profile kernel.1\n";
  for (const std::string &op : binary) {
    text += "func @" + op + two + "i64 { ^e: %r = " + op + ".i64 %a, %b ret %r }\n";
  }
  for (const std::string &c : conditions) {
    text += "func @" + c + two + "i1 { ^e: %r = icmp." + c + ".i64 %a, %b ret %r }\n";
  }
  for (const std::string &op : overflows) {
    text += "func @" + op + two + "(i64, i1) { ^e: %r, %f = " + op + ".i64 %a, %b ret %r, %f }\n";
  }
  text += "func @adc(%a: i64, %b: i64, %c: i1) -> (i64, i1) { ^e: %r, %f = add_carry.i64 %a, %b, %c ret %r, %f }\n"
          "func @sbb(%a: i64, %b: i64, %c: i1) -> (i64, i1) { ^e: %r, %f = sub_borrow.i64 %a, %b, %c ret %r, %f }\n";
  return parsed(text);
}

TEST_F(IrLowerLong, OperationsAtTheEdges) {
  const ir::module before = operations();
  const ir::module m = lowered(before);
  EXPECT_FALSE(has_long(m));
  for (const std::uint64_t a : edges) {
    for (const std::uint64_t b : edges) {
      check_operations(before, m, a, b);
    }
  }
}

// Numbers of all lengths, as division takes different ways.
TEST_F(IrLowerLong, OperationsOnRandomNumbers) {
  const ir::module before = operations();
  const ir::module m = lowered(before);
  std::mt19937_64 random(1);
  for (int i = 0; i < 500; ++i) {
    const std::uint64_t a = random() >> random() % 64U;
    const std::uint64_t b = random() >> random() % 64U;
    check_operations(before, m, a, b);
  }
}

TEST_F(IrLowerLong, UnaryOperations) {
  std::string text = "profile kernel.1\n";
  for (const std::string &op : unary) {
    text += "func @" + op + "(%a: i64) -> i64 { ^e: %r = " + op + ".i64 %a ret %r }\n";
  }
  const ir::module before = parsed(text);
  const ir::module m = lowered(before);
  for (const std::uint64_t a : edges) {
    for (std::size_t i = 0; i < unary.size(); ++i) {
      const std::uint64_t expected = ir::eval(static_cast<ir::int_unary_op>(i), ir::type::i64, a);
      EXPECT_EQ(call(before, m, unary.at(i), {a}), numbers{expected}) << unary.at(i) << " " << a;
    }
  }
}

TEST_F(IrLowerLong, AddressesAsNumbers) {
  const ir::module before = parsed(R"(profile kernel.1
region @s
func @f(%v: i64) -> i64 {
^e:
  %x = stack_slot 8, align 8
  store.i64 @s, %v, %x
  %y = load.i64 @s, %x
  ret %y
}
func @g(%n: i64) -> i64 { ^e: %p = inttoptr %n %m = ptrtoint.i64 %p ret %m }
func @h(%n: i64) -> i8 { ^e: %p = inttoptr %n %m = ptrtoint.i8 %p ret %m })");
  const ir::module m = lowered(before);
  EXPECT_FALSE(has_long(m));
  EXPECT_EQ(call(before, m, "f", {0x123456789ABCDEFU}), numbers{0x123456789ABCDEFU});
  EXPECT_EQ(call(before, m, "g", {0x123456789ABCDEFU}), numbers{0x89ABCDEFU}); // an address has 32 bits there
  EXPECT_EQ(call(before, m, "h", {0x123456789ABCDEFU}), numbers{0xEFU});
}

TEST_F(IrLowerLong, IndirectCalls) {
  const ir::module before = parsed(R"(profile kernel.1
func @near(%a: i64, %b: i32, %c: i64) -> (i64, i32) { ^e: %x = sub.i64 %a, %c ret %x, %b }
func @f(%to: ptr, %a: i64) -> (i64, i32) { ^e: %x, %y = call_indirect @near, %to(%a, 7, 5) ret %x, %y }
func @g(%to: ptr, %a: i64) -> (i64, i32) { ^e: tail_call_indirect @near, %to(3, 8, %a) }
func @h(%to: ptr, %a: i64) -> i64 { ^e: %x, %y = call_indirect @near, 64(%a, 7, %a) ret %x })");
  const ir::module m = lowered(before);
  EXPECT_FALSE(has_long(m));
  EXPECT_EQ(call(before, m, "f", {64, 0x100000003U}), (numbers{0xFFFFFFFEU, 7}));
  EXPECT_EQ(call(before, m, "g", {64, 0x100000003U}), (numbers{0xFFFFFFFF00000000U, 8}));
  EXPECT_EQ(call(before, m, "h", {64, 0x100000003U}), numbers{0});
}

TEST_F(IrLowerLong, Switches) {
  const numbers cases{0, 3, 0xFFFFFFFFU, 0x100000000U, 0x100000003U, 0x7FFFFFFF00000000U, ~std::uint64_t{0}};
  std::string text = "profile kernel.1\nfunc @f(%v: i64, %w: i64) -> i64 { ^e: switch.i64 %v, [";
  for (std::size_t i = 0; i < cases.size(); ++i) {
    text += (i == 0U ? std::string() : std::string(", ")) + std::to_string(cases.at(i)) + ": ^end(" +
            std::to_string(i) + ")";
  }
  const ir::module before = parsed(text + "], ^end(%w) ^end(%r: i64): ret %r }");
  const ir::module m = lowered(before);
  EXPECT_FALSE(has_long(m));
  for (std::size_t i = 0; i < cases.size(); ++i) {
    EXPECT_EQ(call(before, m, "f", {cases.at(i), 1U << 20U}), numbers{i});
    EXPECT_EQ(call(before, m, "f", {cases.at(i) ^ 0x1000000000U, ~std::uint64_t{5}}), numbers{~std::uint64_t{5}});
    EXPECT_EQ(call(before, m, "f", {cases.at(i) ^ 0x10U, 77}), numbers{77});
  }
}

TEST_F(IrLowerLong, ShiftsByConstants) {
  const std::vector<std::pair<std::string, ir::int_op>> shifts{{"shl", ir::int_op::shl},
                                                               {"lshr", ir::int_op::lshr},
                                                               {"ashr", ir::int_op::ashr},
                                                               {"rotl", ir::int_op::rotl},
                                                               {"rotr", ir::int_op::rotr}};
  std::string text = "profile kernel.1\n";
  for (const auto &shift : shifts) {
    for (int n = 0; n < 66; ++n) {
      const std::string by = std::to_string(n);
      text +=
          "func @" + shift.first + by + "(%a: i64) -> i64 { ^e: %r = " + shift.first + ".i64 %a, " + by + " ret %r }\n";
    }
  }
  const ir::module before = parsed(text);
  const ir::module m = lowered(before);
  for (const std::uint64_t a : {0x8123456789ABCDEFU, 0x7EDCBA9876543210U}) {
    for (const auto &shift : shifts) {
      for (std::uint64_t n = 0; n < 66U; ++n) {
        const std::string name = shift.first + std::to_string(n);
        EXPECT_EQ(call(before, m, name, {a}), numbers{ir::eval(shift.second, ir::type::i64, a, n)}) << name;
      }
    }
  }
}

TEST_F(IrLowerLong, ByteOrder) {
  const ir::module before = parsed("profile kernel.1\nregion @m\n"
                                   "func @native(%p: ptr) -> i64 { ^e: %v = load.i64 @m, %p + 8 ret %v }\n"
                                   "func @little(%p: ptr) -> i64 { ^e: %v = load.i64 @m, %p + 8, le ret %v }\n"
                                   "func @big(%p: ptr) -> i64 { ^e: %v = load.i64 @m, %p + 8, be ret %v }\n"
                                   "func @put(%p: ptr, %v: i64) { ^e: store.i64 @m, %v, %p + 8, be ret }\n");
  const ir::module m = lowered(before);
  std::vector<unsigned char> bytes;
  for (unsigned i = 0; i < 24U; ++i) {
    bytes.push_back(static_cast<unsigned char>(i));
  }
  const std::uint64_t at = microjit_test::address(bytes.data());
  EXPECT_EQ(call(before, m, "native", {at}), numbers{0x0F0E0D0C0B0A0908U});
  EXPECT_EQ(call(before, m, "little", {at}), numbers{0x0F0E0D0C0B0A0908U});
  EXPECT_EQ(call(before, m, "big", {at}), numbers{0x08090A0B0C0D0E0FU});
  call(before, m, "put", {at, 0xA0A1A2A3A4A5A6A7U});
  for (unsigned i = 0; i < 24U; ++i) {
    EXPECT_EQ(bytes.at(i), i >= 8U && i < 16U ? 0x98U + i : i);
  }
  // For a target with the other order, the upper half is at the lower address. This host loads each in its own order.
  ir::lowering_options options;
  options.big_endian = true;
  const ir::module other = lowered(before, options);
  EXPECT_EQ(call(before, other, "native", {at}), numbers{0xA3A2A1A0A7A6A5A4U});
  EXPECT_EQ(call(before, other, "little", {at}), numbers{0xA7A6A5A4A3A2A1A0U});
}

TEST_F(IrLowerLong, OffsetAtTheEndOfItsRange) {
  const ir::module before = parsed("profile kernel.1\nregion @m\n"
                                   "func @f(%p: ptr) -> i64 { ^e: %v = load.i64 @m, %p + 2147483647 ret %v }\n"
                                   "func @g(%p: ptr) -> i64 { ^e: %v = load.i64 @m, %p + 2147483643 ret %v }\n");
  const ir::module m = lowered(before);
  std::vector<unsigned char> bytes{1, 2, 3, 4, 5, 6, 7, 8};
  const std::uint64_t at = microjit_test::address(bytes.data());
  EXPECT_EQ(call(before, m, "f", {at - 2147483647U}), numbers{0x0807060504030201U});
  EXPECT_EQ(call(before, m, "g", {at - 2147483643U}), numbers{0x0807060504030201U});
}

// What follows an access belongs to its position again, and not to that of the slow block.
TEST_F(IrLowerLong, SourcePositions) {
  const ir::module m = lowered(parsed("profile kernel.1\nregion @m\nfunc @f(%p: ptr, %c: i1) -> i64 {\n"
                                      "^e: src 7 %v = load.i64 @m, %p, when %c, else ^s() %w = add.i64 %v, 1 ret %w\n"
                                      "slow ^s() -> i64: src 9 resume 5 }"));
  const ir::function &f = m.functions()[0];
  bool found = false;
  for (const ir::block_info &b : f.blocks()) {
    std::uint32_t position = 0;
    for (std::uint32_t i = b.first; i != ir::block::none; i = f.instructions()[i].next) {
      const ir::instruction in = f.instructions()[i];
      if (in.op == ir::opcode::source) {
        position = f.operands(in)[0];
      }
      if (in.op == ir::opcode::add_carry) {
        EXPECT_EQ(position, 7U);
        found = true;
      }
    }
  }
  EXPECT_TRUE(found);
}

TEST_F(IrLowerLong, NamesOfTheHelpersAreTaken) {
  const ir::module before = parsed("profile kernel.1\nexternal @microjit.udivrem64()\n"
                                   "func @f(%a: i64) -> i64 { ^e: %r = udiv.i64 %a, 10 ret %r }\n");
  const auto made = ir::try_lower_long(before, reloco::default_allocator());
  ASSERT_FALSE(made.has_value());
  EXPECT_STREQ(made.error().message, "the functions that divide");
}

/// What `f` of @p m does, which @p before has become. The externals get halves, too.
microjit_test::state run_lowered(const ir::module &before, const ir::module &m, const numbers &a,
                                 const microjit_test::memory &start) {
  using namespace microjit_test;
  memory bytes = start;
  const numbers arguments{address(bytes.data()), a.at(0),         a.at(1),      a.at(2) & 0xFFFFFFFFU,
                          a.at(3) & 0xFFFFU,     a.at(4) & 0xFFU, a.at(5) % 2U, a.at(6)};
  auto whole = [](reloco::span<const std::uint64_t> given, std::size_t i) { return given[i] | given[i + 1U] << 32U; };
  auto engine = [&](ir::symbol callee, reloco::span<const std::uint64_t> given, reloco::span<std::uint64_t> gives) {
    const auto put = [&](std::uint64_t n) {
      gives[0] = n & 0xFFFFFFFFU;
      gives[1] = n >> 32U;
    };
    if (callee == m.find("mix").value()) {
      put(mix(static_cast<std::uint32_t>(given[0]), whole(given, 1)));
    } else if (callee == m.find("many").value()) {
      const two_words r =
          many(whole(given, 0), static_cast<std::uint32_t>(given[2]), static_cast<std::uint16_t>(given[3]),
               static_cast<std::uint8_t>(given[4]), given[5] != 0U, whole(given, 6), whole(given, 8),
               static_cast<std::uint32_t>(given[10]), whole(given, 11));
      put(r.first);
      gives[2] = r.second;
    } else if (callee == m.find("look").value()) {
      put(look(bytes.data()));
    } else {
      gives[0] = touch(bytes.data(), static_cast<std::uint32_t>(given[1])) ? 1U : 0U;
    }
  };
  const numbers results = call(before, m, "f", arguments, engine);
  return state{results, bytes};
}

TEST_F(IrLowerLong, RandomPrograms) {
  const microjit_test::seeds chosen = microjit_test::seeds_to_test(400);
  for (std::uint32_t i = 0; i < chosen.count; ++i) {
    const std::uint32_t seed = chosen.first + i;
    const std::string text = microjit_test::program_for(seed);
    const ir::module before = parsed(text);
    const ir::module m = lowered(before);
    ir::module better = lowered(before);
    ASSERT_FALSE(has_long(m));
    ASSERT_TRUE(ir::try_optimize(better, reloco::default_allocator()).has_value());
    microjit_test::random_inputs inputs(seed);
    for (int round = 0; round < 4; ++round) {
      inputs.next();
      const microjit_test::state expected = microjit_test::interpreted(before, inputs.numbers(), inputs.bytes());
      EXPECT_EQ(run_lowered(before, m, inputs.numbers(), inputs.bytes()), expected);
      EXPECT_EQ(run_lowered(before, better, inputs.numbers(), inputs.bytes()), expected) << "optimized";
      ASSERT_FALSE(::testing::Test::HasFailure()) << "seed " << seed << ", round " << round << "\n" << text;
    }
  }
}

TEST_F(IrLowerLong, Atomics) {
  const ir::module before = parsed("profile kernel.1 region @m func @f(%p: ptr, %v: i64) -> i64 {\n"
                                   "^e: %t = trunc.i32 %v %a, %d = atomic_cmpxchg.i32 @m, 5, %t, %p, seq_cst\n"
                                   "fence seq_cst %b = atomic_rmw.add.i8 @m, 1, %p + 4, relaxed\n"
                                   "%x = zext.i64 %a %y = zext.i64 %b %z = add.i64 %x, %y ret %z }");
  const ir::module m = lowered(before);
  std::vector<std::uint32_t> memory{5, 0xFF};
  EXPECT_EQ(call(before, m, "f", {microjit_test::address(memory.data()), 0x100000007U}), numbers{0x104});
  EXPECT_EQ(memory, (std::vector<std::uint32_t>{7, 0}));
  // Halves cannot be accessed at once.
  const ir::module wide = parsed("profile kernel.1 + atomic_long region @m func @f(%p: ptr) -> i64 {\n"
                                 "^e: br ^x ^x: %a = atomic_load.i64 @m, %p, relaxed ret %a }");
  const auto made = ir::try_lower_long(wide, reloco::default_allocator());
  ASSERT_FALSE(made.has_value());
  EXPECT_EQ(made.error().code, reloco::error::unsupported_operation);
  EXPECT_STREQ(made.error().message, "an atomic access of i64 needs a target with 64 bits");
}

// Nothing enters this block, but it is allowed.
TEST_F(IrLowerLong, SlowBlockWithTwoResults) {
  const ir::module m = lowered(parsed("profile kernel.1 func @f() -> i32 { ^e: ret 1\n"
                                      "slow ^s(%a: i64) -> (i32, i64): resume 1, %a }"));
  EXPECT_FALSE(has_long(m));
}

} // namespace
