// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <microjit/codegen/selection.hpp>
#include <microjit/ir/builder.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/text.hpp>
#include <microjit/ir/verifier.hpp>

#include <reloco/default_allocator.hpp>
#include <reloco/string_view.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace {

using namespace microjit::codegen;
namespace ir = microjit::ir;

selection_rules all_rules() {
  selection_rules rules;
  rules.free_zext = true;
  rules.indexed_access = true;
  rules.most_shift = 3;
  rules.most_sum_shift = 3;
  rules.indexed_offset = true;
  rules.compare_and_use = true;
  rules.compare_memory = true;
  return rules;
}

/// The operations of `@f` that are absorbed, as `opcode` names in order.
std::string absorbed(const std::string &body, const selection_rules &rules = all_rules()) {
  const std::string text = "profile kernel.1 region @m region @n external @x() external @y(i1)\n"
                           "func @f(%p: ptr, %a: i64, %b: i64, %c: i32, %d: i32, %t: i1, %s: i16) -> i64 {\n^e: " +
                           body + "\n}";
  auto m = ir::parse(reloco::string_view(text.data(), text.size()), reloco::default_allocator());
  EXPECT_TRUE(m.has_value()) << m.error().line << ":" << m.error().column << ": " << m.error().message;
  if (!m) {
    return "?";
  }
  const ir::module &made = m.value();
  const ir::function &f = made.functions()[0];
  const auto fine = ir::verify(made, f, reloco::default_allocator());
  EXPECT_TRUE(fine.has_value()) << fine.error().message;
  selection chosen(reloco::default_allocator());
  EXPECT_TRUE(chosen.try_compute(f, rules).has_value());
  std::string all;
  for (std::uint32_t i = 0; i < f.instructions().size(); ++i) {
    if (!chosen.is_absorbed(i)) {
      continue;
    }
    switch (f.instructions()[i].op) {
    case ir::opcode::ptradd:
    case ir::opcode::ptradd_s:
      all += "ptradd ";
      break;
    case ir::opcode::integer:
      all += "shl ";
      break;
    case ir::opcode::icmp:
      all += "icmp ";
      break;
    case ir::opcode::zext:
      all += "zext ";
      break;
    case ir::opcode::load:
      all += "load ";
      break;
    default:
      all += "other ";
      break;
    }
  }
  return all;
}

class CodegenSelection : public ::testing::Test {};

TEST_F(CodegenSelection, Addresses) {
  EXPECT_EQ(absorbed("%q = ptradd %p, %a %v = load.i64 @m, %q + 8 ret %v"), "ptradd ");
  EXPECT_EQ(absorbed("%q = ptradd %p, %a store.i64 @m, %b, %q ret 0"), "ptradd ");
  EXPECT_EQ(absorbed("%i = shl.i64 %a, 3 %q = ptradd %p, %i %v = load.i64 @m, %q ret %v"), "shl ptradd ");
  EXPECT_EQ(absorbed("%i = shl.i64 %a, 3 %q = ptradd_s %p, %i %v = load.i64 @m, %q ret %v"), "shl ptradd ");
  // Both accesses can add it up.
  EXPECT_EQ(absorbed("%q = ptradd %p, %a %v = load.i64 @m, %q store.i64 @m, %v, %q + 8 ret %v"), "ptradd ");
  // An index of 32 bits is already extended with zeros, but not with its sign.
  EXPECT_EQ(absorbed("%q = ptradd %p, %c %v = load.i64 @m, %q ret %v"), "ptradd ");
  EXPECT_EQ(absorbed("%q = ptradd_s %p, %c %v = load.i64 @m, %q ret %v"), "");
}

TEST_F(CodegenSelection, AddressesThatAreNeeded) {
  // Stored itself, or used in another block, it has to be somewhere.
  EXPECT_EQ(absorbed("%q = ptradd %p, %a store.ptr @m, %q, %q ret 0"), "");
  EXPECT_EQ(absorbed("%q = ptradd %p, %a br ^n ^n: %v = load.i64 @m, %q ret %v"), "");
  // Too far, and a shift of 32 bits that would lose what it shifts out.
  EXPECT_EQ(absorbed("%i = shl.i64 %a, 4 %q = ptradd %p, %i %v = load.i64 @m, %q ret %v"), "ptradd ");
  EXPECT_EQ(absorbed("%i = shl.i32 %c, 3 %q = ptradd %p, %i %v = load.i64 @m, %q ret %v"), "ptradd ");
}

// Blocks can be filled in any order, so what uses an address may come before it.
TEST_F(CodegenSelection, BlocksInAnotherOrder) {
  auto m = ir::module::try_create(reloco::default_allocator(), ir::profiles::kernel_1).value();
  const ir::region mem = m.try_add_region("m").value();
  const std::vector<ir::type> parameters{ir::type::ptr, ir::type::i64};
  const std::vector<ir::type> results{ir::type::i64};
  const ir::symbol self = m.try_add_function("f", parameters, results, ir::symbol_kind::internal).value();
  ir::builder build(m, self);
  const ir::block last = build.add_block();
  const ir::block middle = build.add_block();
  build.br(middle);
  build.switch_to(middle);
  const ir::value sum = build.ptradd(build.parameter(0), build.parameter(1));
  build.br(last);
  build.switch_to(last);
  const ir::value loaded = build.load(ir::type::i64, {mem, sum});
  build.ret({loaded});
  ASSERT_TRUE(build.finish().has_value());
  selection chosen(reloco::default_allocator());
  const ir::function &f = m.functions()[0];
  ASSERT_TRUE(chosen.try_compute(f, all_rules()).has_value());
  for (std::uint32_t i = 0; i < f.instructions().size(); ++i) {
    EXPECT_FALSE(chosen.is_absorbed(i));
  }
}

TEST_F(CodegenSelection, ShiftedSums) {
  EXPECT_EQ(absorbed("%i = shl.i64 %a, 2 %v = add.i64 %i, %b ret %v"), "shl ");
  EXPECT_EQ(absorbed("%i = shl.i64 %a, 2 %v = add.i64 %b, %i ret %v"), "shl ");
  // Only one of the two, no difference, and no sum of 16 bits.
  EXPECT_EQ(absorbed("%i = shl.i64 %a, 2 %j = shl.i64 %b, 1 %v = add.i64 %i, %j ret %v"), "shl ");
  EXPECT_EQ(absorbed("%i = shl.i64 %a, 2 %v = sub.i64 %b, %i ret %v"), "");
  EXPECT_EQ(absorbed("%i = shl.i16 %s, 2 %v = add.i16 %s, %i %w = zext.i64 %v ret %w"), "zext ");
  EXPECT_EQ(absorbed("%i = shl.i64 %a, %b %v = add.i64 %b, %i ret %v"), "");
}

TEST_F(CodegenSelection, Comparisons) {
  EXPECT_EQ(absorbed("%k = icmp.ult.i64 %a, %b %v = select.i64 %k, %a, %b ret %v"), "icmp ");
  // Not only the next instruction, and more than one.
  EXPECT_EQ(absorbed("%k = icmp.ult.i64 %a, %b %x = mul.i64 %a, %b %v = select.i64 %k, %x, %b ret %v"), "icmp ");
  EXPECT_EQ(absorbed("%k = icmp.ult.i64 %a, %b %x = select.i64 %k, %a, %b %v = select.i64 %k, %x, 7 ret %v"), "icmp ");
  EXPECT_EQ(absorbed("%k = icmp.ult.i64 %a, %b br_if %k, ^x, ^y ^x: ret 1 ^y: ret 2"), "icmp ");
  // As a number, it has to be in a register.
  EXPECT_EQ(absorbed("%k = icmp.ult.i64 %a, %b call @y(%k) %v = select.i64 %k, %a, %b ret %v"), "");
}

TEST_F(CodegenSelection, ComparisonsWithMemory) {
  const std::string use = " %v = select.i64 %k, %a, %b ret %v";
  EXPECT_EQ(absorbed("%l = load.i64 @m, %p %k = icmp.ult.i64 %l, %b" + use), "load icmp ");
  EXPECT_EQ(absorbed("%l = load.i64 @m, %p %k = icmp.ult.i64 %b, %l" + use), "load icmp ");
  EXPECT_EQ(absorbed("%q = ptradd %p, %a %l = load.i64 @m, %q %k = icmp.ult.i64 %b, %l" + use), "ptradd load icmp ");
  // One of them has to be in a register.
  EXPECT_EQ(absorbed("%l = load.i64 @m, %p %n = load.i64 @m, %p + 8 %k = icmp.ult.i64 %n, %l" + use), "load icmp ");
  EXPECT_EQ(absorbed("%l = load.i64 @m, %p %k = icmp.ult.i64 %l, %l" + use), "icmp ");
  EXPECT_EQ(absorbed("%l = load.i64 @m, %p, volatile %k = icmp.ult.i64 %l, %b" + use), "icmp ");
  EXPECT_EQ(absorbed("%l = load.i64 @m, %p, be %k = icmp.ult.i64 %l, %b" + use), "icmp ");
}

TEST_F(CodegenSelection, MemoryThatChanges) {
  const std::string use = " %v = select.i64 %k, %a, %b ret %v";
  // Before the comparison, and between it and what does it.
  EXPECT_EQ(absorbed("%l = load.i64 @m, %p store.i64 @m, %a, %p %k = icmp.ult.i64 %l, %b" + use), "icmp ");
  EXPECT_EQ(absorbed("%l = load.i64 @m, %p %k = icmp.ult.i64 %l, %b store.i64 @m, %a, %p" + use), "icmp ");
  EXPECT_EQ(absorbed("%l = load.i64 @m, %p call @x() %k = icmp.ult.i64 %l, %b" + use), "icmp ");
  EXPECT_EQ(absorbed("%l = load.i64 @m, %p call_indirect @x, %p() %k = icmp.ult.i64 %l, %b" + use), "icmp ");
  EXPECT_EQ(absorbed("%l = load.i64 @m, %p %x = detour.i64 %t, %a, ^s() %k = icmp.ult.i64 %l, %x" + use +
                     "\nslow ^s() -> i64: resume 1"),
            "icmp ");
  EXPECT_EQ(absorbed("%l = load.i64 @m, %p, when %t, else ^s() %k = icmp.ult.i64 %l, %b" + use +
                     "\nslow ^s() -> i64: resume 1"),
            "icmp ");
  // It is loaded only once, as another thread may write in between.
  EXPECT_EQ(absorbed("%l = load.i64 @m, %p %k = icmp.ult.i64 %l, %b %j = icmp.ult.i64 %l, 9 %x = select.i64 %j, %a, 1"
                     " %v = select.i64 %k, %x, %b ret %v"),
            "icmp icmp ");
  // The two that compare may not see the same.
  EXPECT_EQ(absorbed("%l = load.i64 @m, %p %k = icmp.ult.i64 %l, %b %x = select.i64 %k, %a, 1 store.i64 @m, %a, %p"
                     " %v = select.i64 %k, %x, %b ret %v"),
            "icmp ");
  EXPECT_EQ(absorbed("%l = load.i64 @m, %p %k = icmp.ult.i64 %l, %b store.i64 @m, %a, %p, when %k, else ^s ret 0\n"
                     "slow ^s: resume"),
            "load icmp ");
}

TEST_F(CodegenSelection, NothingWithoutRules) {
  EXPECT_EQ(absorbed("%w = zext.i64 %c %i = shl.i64 %w, 3 %q = ptradd %p, %i %l = load.i64 @m, %q "
                     "%k = icmp.ult.i64 %l, %b %v = select.i64 %k, %a, %b ret %v",
                     selection_rules{}),
            "");
  EXPECT_EQ(absorbed("%w = zext.i64 %c %i = shl.i64 %w, 3 %q = ptradd %p, %i %l = load.i64 @m, %q "
                     "%k = icmp.ult.i64 %l, %b %v = select.i64 %k, %a, %b ret %v"),
            "zext shl ptradd load icmp ");
}

} // namespace
