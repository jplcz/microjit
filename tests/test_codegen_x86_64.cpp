// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "program_runner.hpp"
#include "random_program.hpp"

#include <microjit/codegen/placement.hpp>
#include <microjit/codegen/x86_64.hpp>
#include <microjit/ir/optimizer.hpp>
#include <microjit/ir/text.hpp>
#if defined(__x86_64__) && defined(__linux__)
#include <microjit/os/linux.hpp>
#endif

#include <reloco/default_allocator.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace microjit::codegen;
namespace ir = microjit::ir;
using numbers = std::vector<std::uint64_t>;

ir::module parsed(reloco::string_view text) {
  auto m = ir::parse(text, reloco::default_allocator());
  EXPECT_TRUE(m.has_value()) << m.error().line << ":" << m.error().column << ": " << m.error().message;
  return std::move(m).value();
}

/// The message of the generator's refusal; "" if it accepts.
const char *RELOCO_STATIC_STR refusal(reloco::string_view text, const x86_64_options &options = {}) {
  const ir::module m = parsed(text);
  const auto code = try_compile_x86_64(m, reloco::default_allocator(), options);
  return code ? "" : code.error().message;
}

std::string signature_of(unsigned parameters, unsigned results) {
  std::string text = "(";
  for (unsigned i = 0; i < parameters; ++i) {
    text += (i > 0U ? ", %p" : "%p") + std::to_string(i) + ": i64";
  }
  text += ") -> (i64";
  for (unsigned i = 1; i < results; ++i) {
    text += ", i64";
  }
  return text + ")";
}

class CodegenX86 : public ::testing::Test {};

// Generating is possible on every host.
TEST_F(CodegenX86, RefusesWhatItCannotDo) {
  EXPECT_STREQ(refusal("profile kernel.1 func host @f() -> (i64, i64, i64) { ^e: ret 1, 2, 3 }"),
               "the function has more results than there are registers for them");
  EXPECT_STREQ(
      refusal("profile kernel.1 external @x() -> (i64, i64, i64) func @f() { ^e: %a, %b, %c = call @x() ret }"),
      "the call has more results than there are registers for them");
  const std::string many =
      "profile kernel.1 func @f(%a: i64) -> (i64) { ^e: tail_call @g(%a, 1, 2, 3, 4, 5, 6) }\nfunc @g" +
      signature_of(7, 1) + " { ^e: ret 0 }";
  EXPECT_STREQ(refusal(many), "the tail call passes more arguments on the stack than its function was given");
  x86_64_options tight;
  tight.most_frame = 32;
  EXPECT_STREQ(refusal("profile kernel.1 external @g(i64, i64, i64, i64, i64, i64, i64, i64, i64, i64, i64)\n"
                       "func @f() { ^e: call @g(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11) ret }",
                       tight),
               "the function needs more stack than allowed");
}

TEST_F(CodegenX86, SourcePositions) {
  const ir::module m = parsed("profile kernel.1 func host @f(%a: i32, %b: i32) -> i32 {\n"
                              "^e: src 7 %c = add.i32 %a, %b src 9 %d = mul.i32 %c, %b ret %d }");
  const auto code = try_compile_x86_64(m, reloco::default_allocator());
  ASSERT_TRUE(code.has_value());
  std::vector<std::uint32_t> found;
  std::uint32_t before = 0;
  for (const source_position &each : code.value().positions) {
    EXPECT_GE(each.at, before);
    before = each.at;
    found.push_back(each.number);
  }
  EXPECT_EQ(found, (std::vector<std::uint32_t>{source_position::unknown, 7, 9}));
}

#if defined(__x86_64__) && defined(__linux__)

/// Everything that the generator can use of this CPU.
x86_64_options this_cpu() {
  x86_64_options o;
  RELOCO_UNSAFE("a builtin that takes the names of features") {
    o.popcnt = __builtin_cpu_supports("popcnt") != 0;
    o.bmi1 = __builtin_cpu_supports("bmi") != 0;
    o.lzcnt = __builtin_cpu_supports("lzcnt") != 0;
  }
  return o;
}

using backend = microjit::os::linux_backend_tag;
using microjit_test::address;
using microjit_test::look;
using microjit_test::many;
using microjit_test::memory;
using microjit_test::mix;
using microjit_test::state;
using microjit_test::touch;
using microjit_test::two_words;
/// A module, and its code in executable memory.
class compiled {
public:
  explicit compiled(reloco::string_view text, const x86_64_options &options = {}) : compiled(parsed(text), options) {}
  explicit compiled(ir::module m, const x86_64_options &options = {}) : m_(std::move(m)) {
    context_ = microjit::os::os_backend_traits<backend>::try_create_context().value();
    const auto code = try_compile_x86_64(m_, reloco::default_allocator(), options);
    EXPECT_TRUE(code.has_value()) << code.error().message;
    std::vector<std::uintptr_t> externals(m_.symbols().size());
    set(externals, "mix", address(mix));
    set(externals, "many", address(many));
    set(externals, "touch", address(touch));
    set(externals, "look", address(look));
    placed_.emplace_back(placed_code<backend>::try_place(context_, code.value(), externals).value());
    size_ = code.value().bytes.size();
  }

  /// Calls `f`, whose parameters are like those of a random program.
  state native(const numbers &a, const memory &start) const {
    using type = two_words (*)(unsigned char *, std::uint64_t, std::uint64_t, std::uint32_t, std::uint16_t,
                               std::uint8_t, bool, std::uint64_t);
    memory bytes = start;
    numbers results;
    RELOCO_UNSAFE("this is the signature of `f`") {
      const auto f = reinterpret_cast<type>(placed_.at(0).address(m_.find("f").value()));
      const two_words r =
          f(bytes.data(), a.at(0), a.at(1), static_cast<std::uint32_t>(a.at(2)), static_cast<std::uint16_t>(a.at(3)),
            static_cast<std::uint8_t>(a.at(4)), a.at(5) % 2U == 1U, a.at(6));
      results = {r.first, r.second};
    }
    return state{results, bytes};
  }

  template <class F> F *function(reloco::string_view name) const {
    RELOCO_UNSAFE("the tests name the right type") {
      return reinterpret_cast<F *>(placed_.at(0).address(m_.find(name).value()));
    }
  }
  [[nodiscard]] std::size_t size() const { return size_; }

private:
  void set(std::vector<std::uintptr_t> &externals, reloco::string_view name, std::uintptr_t to) const {
    const auto s = m_.find(name);
    if (s) {
      externals.at(s.value().index) = to;
    }
  }

  ir::module m_;
  microjit::os::os_backend_traits<backend>::context_type context_{};
  std::vector<placed_code<backend>> placed_;
  std::size_t size_ = 0;
};

TEST_F(CodegenX86, Loop) {
  const compiled c(R"(profile kernel.1
func host @sum(%n: i32) -> i64 {
^entry:
  br ^loop(0, %n)
^loop(%sum: i64, %i: i32):
  %wide = zext.i64 %i
  %next = add.i64 %sum, %wide
  %less = sub.i32 %i, 1
  %more = icmp.ne.i32 %less, 0
  br_if %more, ^loop(%next, %less), ^done
^done:
  ret %next
})");
  EXPECT_EQ(c.function<std::uint64_t(std::uint32_t)>("sum")(1000), 500500U);
}

// Every operation in every size with values at the edges, against `eval`.
TEST_F(CodegenX86, IntegersAtTheEdges) {
  const std::vector<std::string> binary{"add",  "sub",  "mul",  "umulh", "smulh", "udiv", "sdiv",
                                        "urem", "srem", "and",  "or",    "xor",   "shl",  "lshr",
                                        "ashr", "rotl", "rotr", "umin",  "umax",  "smin", "smax"};
  const std::vector<std::string> unary{"neg", "not", "clz", "ctz", "popcnt", "bswap"};
  const x86_64_options modern = this_cpu();
  for (const ir::type t : {ir::type::i1, ir::type::i8, ir::type::i16, ir::type::i32, ir::type::i64}) {
    const unsigned bits = ir::integer_bits(t);
    const std::uint64_t mask = ~std::uint64_t{0} >> (64U - bits);
    const std::vector<std::uint64_t> edges{
        0, 1, 2, 7, mask, mask - 1U, mask >> 1U, (mask >> 1U) + 1U, 0x123456789ABCDEFU};
    const std::string name = "i" + std::to_string(bits);
    std::string text = "profile kernel.1\n";
    const std::string parameters = "(%a: " + name + ", %b: " + name + ") -> i64 { ^e: %r = ";
    const std::string finish =
        t == ir::type::i64 ? std::string(" ret %r }\n") : std::string(" %w = zext.i64 %r ret %w }\n");
    for (const std::string &op : binary) {
      text += "func host @" + op + parameters + op + "." + name + " %a, %b" + finish;
    }
    for (const std::string &op : unary) {
      if (op != "bswap" || bits >= 16U) {
        text += "func host @" + op + parameters + op + "." + name + " %a" + finish;
      }
    }
    for (const bool plain : {true, false}) {
      const compiled c(text, plain ? x86_64_options{} : modern);
      for (std::uint64_t a : edges) {
        for (std::uint64_t b : edges) {
          a &= mask;
          b &= mask;
          for (std::size_t i = 0; i < binary.size(); ++i) {
            EXPECT_EQ(c.function<std::uint64_t(std::uint64_t, std::uint64_t)>(binary.at(i))(a, b),
                      ir::eval(static_cast<ir::int_op>(i), t, a, b))
                << binary.at(i) << "." << name << " " << a << ", " << b;
          }
        }
        for (std::size_t i = 0; i < unary.size(); ++i) {
          if (unary.at(i) != "bswap" || bits >= 16U) {
            EXPECT_EQ(c.function<std::uint64_t(std::uint64_t, std::uint64_t)>(unary.at(i))(a & mask, 0),
                      ir::eval(static_cast<ir::int_unary_op>(i), t, a & mask))
                << unary.at(i) << "." << name << " " << a;
          }
        }
      }
    }
  }
}

// 40 values go around in a loop: far more than there are registers, and more than are moved directly.
TEST_F(CodegenX86, ManyBlockParameters) {
  std::string text = "profile kernel.1\nfunc host @f(%n: i64) -> i64 {\n^e: br ^loop(%n";
  std::string parameters;
  std::string turned;
  for (int i = 0; i < 40; ++i) {
    const std::string s = std::to_string(i);
    text += ", " + std::to_string(i * i);
    parameters += ", %x" + s + ": i64";
    turned += ", %x" + std::to_string((i + 1) % 40);
  }
  std::string fixed;
  for (int i = 0; i < 40; ++i) {
    const std::string s = std::to_string(i);
    const std::string n = std::to_string(i + 1);
    fixed += " %m" + n + " = mul.i64 %t" + s + ", 3 %t" + n + " = add.i64 %m" + n + ", %x" + s;
  }
  text += ")\n^loop(%i: i64" + parameters +
          "): %less = sub.i64 %i, 1 %more = icmp.ne.i64 %less, 0\n br_if %more, ^loop(%less" + turned +
          "), ^done\n^done: %t0 = add.i64 0, 0" + fixed + " ret %t40 }";
  const compiled c(text);
  for (const unsigned n : {1U, 2U, 39U, 100U}) {
    std::uint64_t expected = 0;
    for (unsigned i = 0; i < 40U; ++i) {
      const std::uint64_t x = (i + n - 1U) % 40U;
      expected = expected * 3U + x * x;
    }
    EXPECT_EQ(c.function<std::uint64_t(std::uint64_t)>("f")(n), expected);
  }
}

// C++ says nothing about the bits above a small argument. This caller puts garbage there.
TEST_F(CodegenX86, IgnoresGarbageAboveArguments) {
  const compiled c(R"(profile kernel.1
func host @f(%a: i32, %b: i16, %c: i8, %d: i64, %e: i32, %f: i16, %g: i32, %h: i8) -> i64 {
^e:
  %a2 = zext.i64 %a
  %b2 = zext.i64 %b
  %c2 = zext.i64 %c
  %e2 = zext.i64 %e
  %f2 = zext.i64 %f
  %g2 = zext.i64 %g
  %h2 = zext.i64 %h
  %1 = add.i64 %a2, %b2
  %2 = add.i64 %1, %c2
  %3 = add.i64 %2, %d
  %4 = add.i64 %3, %e2
  %5 = add.i64 %4, %f2
  %6 = add.i64 %5, %g2
  %7 = add.i64 %6, %h2
  ret %7
})");
  using full = std::uint64_t;
  const auto f = c.function<full(full, full, full, full, full, full, full, full)>("f");
  const full garbage = 0xABCDEF0100000000U;
  EXPECT_EQ(f(garbage | 1U, garbage | 0x50002U, garbage | 0x704U, 8, garbage | 16U, garbage | 0x90020U, garbage | 64U,
              garbage | 0x7780U),
            0xFFU);
}

void compare_with_interpreter(std::uint32_t first, std::uint32_t count) {
  const x86_64_options modern = this_cpu();
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::uint32_t seed = first + i;
    const std::string text = microjit_test::random_program(seed).make();
    const ir::module m = parsed(text);
    ir::module better = parsed(text);
    ASSERT_TRUE(ir::try_optimize(better, reloco::default_allocator()).has_value());
    const x86_64_options options = seed % 2U == 0U ? modern : x86_64_options{};
    const compiled plain(parsed(text), options);
    const compiled optimized(std::move(better), options);
    microjit_test::random_inputs inputs(seed);
    for (int round = 0; round < 6; ++round) {
      inputs.next();
      const state expected = microjit_test::interpreted(m, inputs.numbers(), inputs.bytes());
      EXPECT_EQ(plain.native(inputs.numbers(), inputs.bytes()), expected);
      EXPECT_EQ(optimized.native(inputs.numbers(), inputs.bytes()), expected) << "optimized";
      ASSERT_FALSE(::testing::Test::HasFailure()) << "seed " << seed << ", round " << round << "\n" << text;
    }
  }
}

TEST_F(CodegenX86, RandomPrograms) {
  const microjit_test::seeds chosen = microjit_test::seeds_to_test(400);
  compare_with_interpreter(chosen.first, chosen.count);
}

#endif

} // namespace
