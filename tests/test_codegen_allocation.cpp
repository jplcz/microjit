// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <microjit/codegen/allocation.hpp>
#include <microjit/codegen/selection.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/text.hpp>

#include <reloco/array.hpp>
#include <reloco/default_allocator.hpp>
#include <reloco/string_view.hpp>

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

namespace {

using namespace microjit::codegen;
namespace ir = microjit::ir;

constexpr reloco::array<std::uint8_t, 3> argument_numbers{{5, 1, 4}};
/// Registers 1 to 4 are lost in calls, 6 and 7 are kept, and the arguments are in 5, where no value lives, 1 and 4.
constexpr register_file registers{0x1EU, 0xC0U, argument_numbers};

/// The registers of all values that are not constants; -1 for a slot. The parameters of all blocks come first.
std::vector<int> homes(const std::string &text) {
  auto m = ir::parse(reloco::string_view(text.data(), text.size()), reloco::default_allocator());
  EXPECT_TRUE(m.has_value()) << m.error().line << ":" << m.error().column << ": " << m.error().message;
  std::vector<int> all;
  if (!m) {
    return all;
  }
  const ir::module &made = m.value();
  const ir::function &f = made.functions()[0];
  selection chosen(reloco::default_allocator());
  EXPECT_TRUE(chosen.try_compute(f, selection_rules{}).has_value());
  allocation given(reloco::default_allocator());
  EXPECT_TRUE(given.try_compute(f, chosen, registers).has_value());
  for (std::uint32_t v = 0; v < f.values().size(); ++v) {
    if (f.values()[v].kind != ir::value_kind::constant) {
      const location l = given.home(ir::value{v});
      all.push_back(l.where == location::kind::reg ? static_cast<int>(l.index) : -1);
    }
  }
  return all;
}

class CodegenAllocation : public ::testing::Test {};

TEST_F(CodegenAllocation, ParametersStayWhereTheyArrive) {
  // The first arrives where nothing can live, and must not take the place of another.
  const std::vector<int> found =
      homes("profile kernel.1 func @f(%a: i64, %b: i64, %c: i64) -> i64 {\n"
            "^e: %x = add.i64 %a, %b %y = add.i64 %x, %c %z = add.i64 %y, %a %w = add.i64 %z, %b "
            "%v = add.i64 %w, %c ret %v }");
  ASSERT_EQ(found.size(), 8U);
  EXPECT_EQ(found.at(1), 1);
  EXPECT_EQ(found.at(2), 4);
  EXPECT_NE(found.at(0), 1);
  EXPECT_NE(found.at(0), 4);
}

TEST_F(CodegenAllocation, NotIfACallWouldChangeThem) {
  const std::vector<int> found = homes("profile kernel.1 external @g() func @f(%a: i64, %b: i64) -> i64 {\n"
                                       "^e: call @g() %x = add.i64 %a, %b ret %x }");
  ASSERT_EQ(found.size(), 3U);
  EXPECT_GE(found.at(0), 6);
  EXPECT_GE(found.at(1), 6);
}

TEST_F(CodegenAllocation, ArgumentsOfCalls) {
  const std::vector<int> found = homes("profile kernel.1 external @g(i64, i64, i64) func @f(%a: i64) {\n"
                                       "^e: %x = mul.i64 %a, 3 %y = mul.i64 %a, 5 call @g(1, %y, %x) ret }");
  EXPECT_EQ(found, (std::vector<int>{1, 4, 1}));
}

TEST_F(CodegenAllocation, LoopsWithoutMoves) {
  const std::vector<int> found =
      homes("profile kernel.1 func @f(%a: i64, %b: i64) -> i64 {\n"
            "^e: %s = mul.i64 %a, %b br ^loop(%s, %b)\n"
            "^loop(%p: i64, %q: i64): %m = mul.i64 %p, %q %n = sub.i64 %q, 1 %k = icmp.ne.i64 %n, 0\n"
            " br_if %k, ^loop(%m, %n), ^done\n^done: ret %m }");
  ASSERT_EQ(found.size(), 8U);
  const std::vector<int> start{found.at(4), found.at(1)};
  const std::vector<int> inside{found.at(2), found.at(3)};
  const std::vector<int> next{found.at(5), found.at(6)};
  EXPECT_EQ(start, inside);
  EXPECT_EQ(inside, next);
}

TEST_F(CodegenAllocation, BothWaysToOneParameter) {
  const std::vector<int> found =
      homes("profile kernel.1 func @f(%a: i64, %b: i64, %t: i1) -> i64 {\n^e: br_if %t, ^x, ^y\n"
            "^x: %p = mul.i64 %a, 3 br ^z(%p)\n^y: %q = mul.i64 %b, 5 br ^z(%q)\n^z(%r: i64): ret %r }");
  ASSERT_EQ(found.size(), 6U);
  EXPECT_EQ(found.at(3), found.at(5));
  EXPECT_EQ(found.at(4), found.at(5));
}

} // namespace
