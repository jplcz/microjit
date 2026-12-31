// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "program_runner.hpp"
#include "random_program.hpp"

#include <microjit/ir/interpreter.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/optimizer.hpp>
#include <microjit/ir/text.hpp>
#include <microjit/ir/verifier.hpp>

#include <microfmt/sinks/memory_buffer.hpp>
#include <reloco/default_allocator.hpp>
#include <reloco/span.hpp>
#include <reloco/stack_allocator.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace microjit;

ir::module parsed(const std::string &text) {
  auto m = ir::parse(text, reloco::default_allocator());
  EXPECT_TRUE(m.has_value()) << m.error().message << "\n" << text;
  return std::move(m).value();
}

std::string printed(const ir::module &m) {
  std::string text;
  microfmt::memory_buffer<256> out;
  EXPECT_TRUE(ir::try_print(out.as_sink(), m, reloco::default_allocator()).has_value());
  for (const char c : out.view()) {
    text.push_back(c);
  }
  return text;
}

const std::string head = "profile kernel.1\nregion @m\nregion @ctx\nregion @rom readonly\n"
                         "external @pure(i32) -> i32 pure\nexternal @reads(ptr) reads(@ctx) writes(@m)\n"
                         "external @any()\n";

/// The functions of @p text after optimizing them.
std::string optimized(const std::string &text) {
  ir::module m = parsed(head + text);
  EXPECT_TRUE(ir::try_optimize(m, reloco::default_allocator()).has_value());
  for (const ir::function &f : m.functions()) {
    const auto fine = ir::verify(m, f, reloco::default_allocator());
    EXPECT_TRUE(fine.has_value()) << fine.error().message;
  }
  return printed(m);
}

/// Optimizing @p text gives @p better, which nothing can be done about any more.
void expect(const std::string &text, const std::string &better) {
  const std::string wanted = printed(parsed(head + better));
  EXPECT_EQ(optimized(text), wanted);
  EXPECT_EQ(optimized(better), wanted);
}

/// The same for the body of a function of an `i32`, an `i32`, an `i1` and a pointer.
void expect_body(const std::string &body, const std::string &better) {
  const std::string start = "func @f(%a: i32, %b: i32, %c: i1, %p: ptr) -> i32 {\n^e:\n";
  expect(start + body + "\n}", start + better + "\n}");
}

class IrOptimizer : public ::testing::Test {};

TEST_F(IrOptimizer, Arithmetic) {
  expect_body("%x = mul.i32 6, 7 ret %x", "ret 42");
  expect_body("%x = add.i32 %a, 0 %y = mul.i32 %x, 1 ret %y", "ret %a");
  expect_body("%x = add.i32 %a, 5 %y = sub.i32 %x, 7 ret %y", "%x = add.i32 %a, -2 ret %x");
  expect_body("%x = mul.i32 %a, 8 ret %x", "%x = shl.i32 %a, 3 ret %x");
  expect_body("%x = urem.i32 %a, 16 ret %x", "%x = and.i32 %a, 15 ret %x");
  expect_body("%x = udiv.i32 %a, 0 ret %x", "ret -1");
  expect_body("%x = shl.i32 %a, 33 ret %x", "%x = shl.i32 %a, 1 ret %x");
  expect_body("%x = xor.i32 %a, %a ret %x", "ret 0");
  expect_body("%x = zext.i64 %a %y = trunc.i32 %x ret %y", "ret %a");
  expect_body("%x = trunc.i8 %a %y = zext.i32 %x ret %y", "%x = and.i32 %a, 255 ret %x");
  expect_body("%x, %o = sadd_overflow.i32 %a, %b ret %x", "%x = add.i32 %a, %b ret %x");
}

TEST_F(IrOptimizer, Conditions) {
  expect_body("%x = icmp.ult.i32 %a, %b %y = xor.i1 %x, 1 %z = select.i32 %y, %a, %b ret %z",
              "%y = icmp.uge.i32 %a, %b %z = select.i32 %y, %a, %b ret %z");
  expect_body("%w = zext.i32 %c %x = icmp.ne.i32 %w, 0 %y = select.i32 %x, %a, %b ret %y",
              "%y = select.i32 %c, %a, %b ret %y");
  expect_body("%x = sub.i32 %a, %b %y = icmp.eq.i32 %x, 0 %z = zext.i32 %y ret %z",
              "%y = icmp.eq.i32 %a, %b %z = zext.i32 %y ret %z");
  expect_body("%x = icmp.ult.i32 5, 3 %y = select.i32 %x, %a, %b ret %y", "ret %b");
}

TEST_F(IrOptimizer, NothingTwice) {
  expect_body("%x = add.i32 %a, %b %y = add.i32 %b, %a %z = mul.i32 %x, %y ret %z",
              "%x = add.i32 %a, %b %z = mul.i32 %x, %x ret %z");
  expect_body("%x = call @pure(%a) %y = call @pure(%a) %z = sub.i32 %x, %y %w = call @pure(3) ret %z", "ret 0");
  // Not in a block that does not lead here.
  const std::string apart = R"(func @f(%a: i32, %c: i1) -> i32 {
^e:
  br_if %c, ^x, ^y
^x:
  %1 = mul.i32 %a, %a
  ret %1
^y:
  %2 = mul.i32 %a, %a
  %3 = add.i32 %2, 1
  ret %3
})";
  expect(apart, apart);
}

TEST_F(IrOptimizer, GuestRegisters) {
  // Two guest instructions that write the same register: one load, one store.
  expect_body(R"(
  %1 = load.i32 @ctx, %p + 40, aligned
  %2 = add.i32 %1, 1
  store.i32 @ctx, %2, %p + 40, aligned
  store.i32 @m, %a, %p
  %3 = load.i32 @ctx, %p + 40, aligned
  %4 = add.i32 %3, 1
  store.i32 @ctx, %4, %p + 40, aligned
  ret 0)",
              R"(
  %1 = load.i32 @ctx, %p + 40, aligned
  store.i32 @m, %a, %p
  %4 = add.i32 %1, 2
  store.i32 @ctx, %4, %p + 40, aligned
  ret 0)");
}

TEST_F(IrOptimizer, MemoryThatMayHaveChanged) {
  const auto same = [](const std::string &body) { expect_body(body, body); };
  // An access that overlaps, another pointer, and a call that writes.
  same("%1 = load.i32 @m, %p store.i8 @m, 1, %p + 3 %2 = load.i32 @m, %p %3 = add.i32 %1, %2 ret %3");
  same("%q = ptradd %p, %a %1 = load.i32 @m, %p store.i8 @m, 1, %q %2 = load.i32 @m, %p %3 = add.i32 %1, %2 ret %3");
  same("%1 = load.i32 @m, %p call @reads(%p) %2 = load.i32 @m, %p %3 = add.i32 %1, %2 ret %3");
  // The call reads one region only.
  same("store.i32 @ctx, %a, %p call @reads(%p) store.i32 @ctx, %b, %p ret 0");
  expect_body("store.i32 @m, %a, %p call @reads(%p) store.i32 @m, %b, %p ret 0",
              "call @reads(%p) store.i32 @m, %b, %p ret 0");
  // Volatile accesses stay, and so does what a guard may leave behind.
  same("%1 = load.i32 @m, %p, volatile %2 = load.i32 @m, %p, volatile store.i32 @m, 0, %p, volatile "
       "store.i32 @m, 0, %p, volatile ret 0");
  same("store.i32 @m, %a, %p guard %c, ^out store.i32 @m, %b, %p ret 0 exit ^out: ret 1");
  // Other bytes of the value.
  same("store.i32 @m, %a, %p, le %1 = load.i32 @m, %p, be ret %1");
  expect_body("%1 = load.i32 @rom, %p call @any() %2 = load.i32 @rom, %p %3 = sub.i32 %1, %2 ret %3",
              "call @any() ret 0");
}

TEST_F(IrOptimizer, KnownConditions) {
  expect_body(R"(
  guard %c, ^out
  guard %c, ^out
  br_if %c, ^x, ^y
^x:
  ret %a
^y:
  ret %b
exit ^out:
  ret 1)",
              "guard %c, ^out ret %a exit ^out: ret 1");
}

TEST_F(IrOptimizer, SlowBlocks) {
  // The address is known to be memory, so nothing enters the slow block.
  expect_body(R"(
  guard %c, ^out
  %1 = load.i32 @m, %p, when %c, else ^slow(%a)
  ret %1
slow ^slow(%x: i32) -> i32:
  call @any()
  resume %x
exit ^out:
  ret 1)",
              "guard %c, ^out %1 = load.i32 @m, %p ret %1 exit ^out: ret 1");
  // The slow block may change registers, and must not be entered twice for one of these.
  const std::string both = R"(
  %1 = load.i32 @ctx, %p + 8
  %2 = load.i32 @m, %p, when %c, else ^slow
  %3 = load.i32 @m, %p, when %c, else ^slow
  %4 = load.i32 @ctx, %p + 8
  %5 = sub.i32 %1, %4
  ret %5
slow ^slow -> i32:
  call @any()
  resume %a)";
  expect_body(both, both);
}

TEST_F(IrOptimizer, Loop) {
  // A register that the loop does not change, one that it does, and one that nothing uses.
  expect(R"(func @f(%n: i32, %k: i32, %p: ptr) -> i32 {
^e:
  %limit = load.i32 @rom, %p
  br ^loop(%n, %k, 0)
^loop(%i: i32, %same: i32, %unused: i32):
  %again = load.i32 @rom, %p
  %j = sub.i32 %i, %same
  %u = add.i32 %unused, 1
  %more = icmp.ugt.i32 %j, %again
  br_if %more, ^next, ^done
^next:
  br ^loop(%j, %same, %u)
^done:
  ret %limit
})",
         R"(func @f(%n: i32, %k: i32, %p: ptr) -> i32 {
^e:
  %limit = load.i32 @rom, %p
  br ^loop(%n)
^loop(%i: i32):
  %j = sub.i32 %i, %k
  %more = icmp.ult.i32 %limit, %j
  br_if %more, ^loop(%j), ^done
^done:
  ret %limit
})");
}

/// What the only function of @p m gives for @p a.
std::uint64_t result(const ir::module &m, std::uint64_t a) {
  std::vector<std::uint64_t> results(1);
  const std::vector<std::uint64_t> arguments{a};
  auto engine = [](ir::symbol, reloco::span<const std::uint64_t>, reloco::span<std::uint64_t>) {};
  ir::interpreter run(m, engine, reloco::default_allocator());
  EXPECT_TRUE(run.try_call(ir::symbol{0}, arguments, results, 100).has_value());
  return results.at(0);
}

/// Every operation with a constant on either side, and with the same value on both, gives what it gave before.
TEST_F(IrOptimizer, KeepsTheResultsOfOperations) {
  const std::vector<std::string> binary{
      "add",           "sub",           "mul",          "umulh",    "smulh",    "udiv",     "sdiv",     "urem",
      "srem",          "and",           "or",           "xor",      "shl",      "lshr",     "ashr",     "rotl",
      "rotr",          "umin",          "umax",         "smin",     "smax",     "icmp.eq",  "icmp.ne",  "icmp.ult",
      "icmp.ule",      "icmp.ugt",      "icmp.uge",     "icmp.slt", "icmp.sle", "icmp.sgt", "icmp.sge", "sadd_overflow",
      "ssub_overflow", "smul_overflow", "umul_overflow"};
  for (const ir::type t : {ir::type::i1, ir::type::i8, ir::type::i32, ir::type::i64}) {
    const unsigned bits = ir::integer_bits(t);
    const std::uint64_t mask = ~std::uint64_t{0} >> (64U - bits);
    const std::vector<std::uint64_t> edges{0,    1,    2 & mask,  3 & mask,   8 & mask,
                                           bits, mask, mask - 1U, mask >> 1U, (mask >> 1U) + 1U};
    const std::string name = "i" + std::to_string(bits);
    for (const std::string &op : binary) {
      const bool compares = op.at(0) == 'i';
      const bool flags = op.size() > 8U && !compares;
      std::vector<std::string> operands{"%a, %a"};
      for (const std::uint64_t c : edges) {
        operands.push_back("%a, " + std::to_string(c & mask));
        operands.push_back(std::to_string(c & mask) + ", %a");
      }
      for (const std::string &each : operands) {
        // Twice: the second time on the result, with a constant. A comparison is also inverted.
        std::string text = "profile kernel.1 func @f(%a: " + name + ") -> " + (compares || flags ? "i1" : name) +
                           " { ^e: %r" + (flags ? ", %o" : "") + " = " + op + "." + name + " " + each;
        text += compares ? " %s = xor.i1 %r, 1 ret %s }"
                : flags  ? " %z = icmp.ne." + name + " %r, 1 %s = xor.i1 %o, %z ret %s }"
                         : " %s = " + op + "." + name + " %r, 3 ret %s }";
        const ir::module m =
            parsed(t == ir::type::i1 && !compares && !flags ? text.replace(text.rfind(", 3"), 3, ", 1") : text);
        ir::module better = parsed(printed(m));
        ASSERT_TRUE(ir::try_optimize(better, reloco::default_allocator()).has_value());
        for (const std::uint64_t a : edges) {
          ASSERT_EQ(result(better, a & mask), result(m, a & mask)) << a << "\n" << text << "\n" << printed(better);
        }
      }
    }
  }
}

/// A condition and its opposite, with values that are not known.
TEST_F(IrOptimizer, OppositeConditions) {
  for (const auto &[one, other] : std::vector<std::pair<std::string, std::string>>{
           {"eq", "ne"}, {"ult", "uge"}, {"ule", "ugt"}, {"slt", "sge"}, {"sle", "sgt"}}) {
    for (const bool first : {true, false}) {
      const std::string from = first ? one : other;
      const std::string to = first ? other : one;
      expect_body("%x = icmp." + from + ".i32 %a, %b %y = not.i1 %x %z = zext.i32 %y ret %z",
                  "%x = icmp." + to + ".i32 %a, %b %z = zext.i32 %x ret %z");
    }
  }
}

TEST_F(IrOptimizer, SlowStore) {
  const std::string body = R"(
  %1 = load.i32 @ctx, %p + 8
  store.i32 @m, %a, %p, when %c, else ^slow
  %2 = load.i32 @ctx, %p + 8
  %3 = sub.i32 %1, %2
  ret %3
slow ^slow:
  store.i32 @ctx, %b, %p + 8
  resume)";
  expect_body(body, body);
}

TEST_F(IrOptimizer, RefusesWhatIsNoFunction) {
  ir::module m = parsed(head + "func @f() { ^e: ret }");
  EXPECT_FALSE(ir::try_optimize(m, m.find("pure").value(), reloco::default_allocator()).has_value());
  EXPECT_FALSE(ir::try_optimize(m, ir::symbol{}, reloco::default_allocator()).has_value());
}

TEST_F(IrOptimizer, KeepsTheFunctionIfMemoryRunsOut) {
  const std::string text = head + R"(func @f(%a: i32, %c: i1, %p: ptr) -> i32 {
^e:
  %1 = add.i32 %a, 0
  store.i32 @m, %1, %p
  store.i32 @m, 5, %p
  br_if %c, ^x, ^y(%1, 3)
^x:
  %2 = mul.i32 %1, 8
  br ^y(%2, 4)
^y(%r: i32, %unused: i32):
  ret %r
})";
  const std::string before = printed(parsed(text));
  std::size_t failed = 0;
  std::size_t done = 0;
  for (std::size_t size = 64; size <= 32768U; size += 64) {
    ir::module m = parsed(text);
    std::vector<std::byte> memory(size);
    RELOCO_UNSAFE("only this function uses the memory, and it outlives the optimizer") {
      reloco::stack_allocator small(reloco::stack_allocator_context(memory.data(), memory.size()));
      const auto result = ir::try_optimize(m, small.ref());
      EXPECT_EQ(printed(m) == before, !result.has_value());
      ++(result ? done : failed);
      if (!result) {
        EXPECT_EQ(result.error().code, reloco::error::allocation_failed);
      }
    }
  }
  EXPECT_GT(failed, 10U);
  EXPECT_GT(done, 10U);
}

TEST_F(IrOptimizer, RandomPrograms) {
  const microjit_test::seeds chosen = microjit_test::seeds_to_test(300);
  std::size_t before = 0;
  std::size_t after = 0;
  for (std::uint32_t i = 0; i < chosen.count; ++i) {
    const std::uint32_t seed = chosen.first + i;
    const std::string text = microjit_test::random_program(seed).make();
    const ir::module m = parsed(text);
    ir::module better = parsed(text);
    ir::optimizer_options options;
    options.rounds = 1U + seed % 5U;
    ASSERT_TRUE(ir::try_optimize(better, reloco::default_allocator(), options).has_value());
    for (const ir::function &f : better.functions()) {
      const auto fine = ir::verify(better, f, reloco::default_allocator());
      ASSERT_TRUE(fine.has_value()) << "seed " << seed << ": " << fine.error().message << "\n" << text;
      after += f.instructions().size();
    }
    for (const ir::function &f : m.functions()) {
      before += f.instructions().size();
    }
    microjit_test::random_inputs inputs(seed);
    for (int round = 0; round < 6; ++round) {
      inputs.next();
      const microjit_test::state expected = microjit_test::interpreted(m, inputs.numbers(), inputs.bytes());
      ASSERT_EQ(microjit_test::interpreted(better, inputs.numbers(), inputs.bytes()), expected)
          << "seed " << seed << ", round " << round << "\n"
          << text << "\n"
          << printed(better);
    }
  }
  EXPECT_LT(after, before);
  RecordProperty("instructions_before", std::to_string(before));
  RecordProperty("instructions_after", std::to_string(after));
}

} // namespace
