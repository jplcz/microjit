// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file codegen_checks.hpp
 * @brief What the code of every generator for a 64-bit target has to do, when it runs on such a CPU.
 *
 * `Target` has `options`, and `compile(module, options)`.
 */

#include "program_runner.hpp"
#include "random_program.hpp"
#include "random_variables.hpp"

#include <microjit/codegen/placement.hpp>
#include <microjit/ir/eval.hpp>
#include <microjit/ir/optimizer.hpp>
#include <microjit/ir/text.hpp>
#if defined(__linux__)
#include <microjit/os/linux.hpp>
#endif

#include <reloco/default_allocator.hpp>
#include <reloco/scope.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace microjit_test {

namespace ir = microjit::ir;
using numbers = std::vector<std::uint64_t>;

inline ir::module parsed(reloco::string_view text) {
  auto m = ir::parse(text, reloco::default_allocator());
  EXPECT_TRUE(m.has_value()) << m.error().line << ":" << m.error().column << ": " << m.error().message;
  return std::move(m).value();
}

/// The message of the generator's refusal; "" if it accepts.
template <class Target>
const char *RELOCO_STATIC_STR refusal(reloco::string_view text, const typename Target::options &options = {}) {
  const ir::module m = parsed(text);
  const auto code = Target::compile(m, options);
  return code ? "" : code.error().message;
}

template <class Target> void check_refusals(unsigned registers) {
  EXPECT_STREQ(refusal<Target>("profile kernel.1 func host @f() -> (i64, i64, i64) { ^e: ret 1, 2, 3 }"),
               "the function has more results than there are registers for them");
  EXPECT_STREQ(
      refusal<Target>("profile kernel.1 external @x() -> (i64, i64, i64) func @f() { ^e: %a, %b, %c = call @x() ret }"),
      "the call has more results than there are registers for them");
  std::string types = "i64";
  std::string parameters = "%p0: i64";
  std::string passed = "%a";
  for (unsigned i = 1; i <= registers; ++i) {
    types += ", i64";
    parameters += ", %p" + std::to_string(i) + ": i64";
    passed += ", " + std::to_string(i);
  }
  const std::string many = "profile kernel.1 func @f(%a: i64) -> i64 { ^e: tail_call @g(" + passed + ") }\nfunc @g(" +
                           parameters + ") -> i64 { ^e: ret 0 }";
  EXPECT_STREQ(refusal<Target>(many), "the tail call passes more arguments on the stack than its function was given");
  typename Target::options tight;
  tight.most_frame = 0;
  const std::string calls =
      "profile kernel.1 external @g(" + types + ")\nfunc @f(%a: i64) { ^e: call @g(" + passed + ") ret }";
  EXPECT_STREQ(refusal<Target>(calls, tight), "the function needs more stack than allowed");
}

template <class Target> void check_source_positions() {
  const ir::module m = parsed("profile kernel.1 func host @f(%a: i32, %b: i32) -> i32 {\n"
                              "^e: src 7 %c = add.i32 %a, %b src 9 %d = mul.i32 %c, %b ret %d }");
  const auto code = Target::compile(m, {});
  ASSERT_TRUE(code.has_value());
  std::vector<std::uint32_t> found;
  std::uint32_t before = 0;
  for (const microjit::codegen::source_position &each : code.value().positions) {
    EXPECT_GE(each.at, before);
    before = each.at;
    found.push_back(each.number);
  }
  EXPECT_EQ(found, (std::vector<std::uint32_t>{microjit::codegen::source_position::unknown, 7, 9}));
}

/// The code of all of @p text, as numbers of `T`.
template <class Target, class T>
std::vector<T> instructions_of(reloco::string_view text, const typename Target::options &options = {}) {
  const ir::module m = parsed(text);
  const auto code = Target::compile(m, options);
  EXPECT_TRUE(code.has_value()) << code.error().message;
  std::vector<T> all;
  for (std::size_t i = 0; code && i + sizeof(T) <= code.value().bytes.size(); i += sizeof(T)) {
    std::uint32_t one = 0;
    for (std::size_t k = 0; k < sizeof(T); ++k) {
      one |= std::uint32_t{code.value().bytes[i + k]} << 8U * k;
    }
    all.push_back(static_cast<T>(one));
  }
  return all;
}

/// The instructions about the order of memory for an operation, of which @p matters finds those that count. Threads
/// rarely show that one is missing, and an emulator may never.
template <class Target, class T, class Matters>
std::vector<T> order_of_memory(const std::string &operation, Matters matters,
                               const typename Target::options &options = {}) {
  const std::string text =
      "profile kernel.1 region @m func @f(%p: ptr, %a: i32, %b: i32) -> i32 {\n^e: " + operation + "\nret %a }";
  std::vector<T> found;
  for (const T each : instructions_of<Target, T>(text, options)) {
    if (matters(each)) {
      found.push_back(each);
    }
  }
  return found;
}

#if defined(__linux__)

/// How far the frame of a function is from where calling conventions want it, with garbage above the 16 bits that
/// generated code expects.
[[gnu::noinline]] inline std::uint32_t misaligned() {
  std::uintptr_t frame = 0;
  RELOCO_UNSAFE("only the address counts") { frame = reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0)); }
  return static_cast<std::uint32_t>(frame % 16U) | 0xABCD0000U;
}

/// Has something above the 16 bits that generated code expects.
[[gnu::noinline]] inline std::uint32_t garbage(std::uint32_t n) { return n ^ 0xABCD1234U; }

/// Memory of generated code: fills it, and says later whether it is as it was.
[[gnu::noinline]] inline void fill(unsigned char *to, std::uint32_t size, std::uint32_t with) {
  RELOCO_UNSAFE("the program passes the size of the slot") { std::fill_n(to, size, static_cast<unsigned char>(with)); }
}
[[gnu::noinline]] inline std::uint32_t differing(const unsigned char *from, std::uint32_t size, std::uint32_t with) {
  std::uint32_t found = 0;
  RELOCO_UNSAFE("the program passes the size of the slot") {
    for (std::uint32_t i = 0; i < size; ++i) {
      found += from[i] != static_cast<unsigned char>(with) ? 1U : 0U;
    }
  }
  return found;
}

/// A module, and its code in executable memory.
template <class Target> class compiled {
public:
  using backend = microjit::os::linux_backend_tag;

  explicit compiled(reloco::string_view text, const typename Target::options &options = {})
      : compiled(parsed(text), options) {}
  explicit compiled(ir::module m, const typename Target::options &options = {}) : m_(std::move(m)) {
    context_ = microjit::os::os_backend_traits<backend>::try_create_context().value();
    const auto code = Target::compile(m_, options);
    EXPECT_TRUE(code.has_value()) << code.error().message;
    std::vector<std::uintptr_t> externals(m_.symbols().size());
    set(externals, "mix", address(mix));
    set(externals, "many", address(many));
    set(externals, "touch", address(touch));
    set(externals, "look", address(look));
    set(externals, "peek", address(peek));
    set(externals, "misaligned", address(misaligned));
    set(externals, "garbage", address(garbage));
    set(externals, "fill", address(fill));
    set(externals, "differing", address(differing));
    placed_.emplace_back(microjit::codegen::placed_code<backend>::try_place(context_, code.value(), externals).value());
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

  /// The address of a function.
  [[nodiscard]] std::uintptr_t at(const char *RELOCO_STATIC_STR name) const {
    return placed_.at(0).address(m_.find(name).value());
  }
  /// Makes a link lead there, or to its resolver if that is 0. False if there is no such link.
  bool link(const char *RELOCO_STATIC_STR name, std::uintptr_t to) {
    const ir::symbol which = m_.find(name).value();
    return (to == 0U ? placed_.at(0).try_reset_link(which) : placed_.at(0).try_set_link(which, to)).has_value();
  }

private:
  void set(std::vector<std::uintptr_t> &externals, reloco::string_view name, std::uintptr_t to) const {
    const auto s = m_.find(name);
    if (s) {
      externals.at(s.value().index) = to;
    }
  }

  ir::module m_;
  microjit::os::os_backend_traits<backend>::context_type context_{};
  std::vector<microjit::codegen::placed_code<backend>> placed_;
};

template <class Target> void check_loop() {
  const compiled<Target> c(R"(profile kernel.1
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
  EXPECT_EQ(c.template function<std::uint64_t(std::uint32_t)>("sum")(1000), 500500U);
}

/// Values of type @p t at which operations do something special.
inline std::vector<std::uint64_t> edges_of(ir::type t) {
  const std::uint64_t mask = ~std::uint64_t{0} >> (64U - ir::integer_bits(t));
  std::vector<std::uint64_t> edges;
  for (const std::uint64_t each : {std::uint64_t{0}, std::uint64_t{1}, std::uint64_t{2}, std::uint64_t{7}, mask,
                                   mask - 1U, mask >> 1U, (mask >> 1U) + 1U, std::uint64_t{0x123456789ABCDEFU}}) {
    if (std::find(edges.begin(), edges.end(), each & mask) == edges.end()) {
      edges.push_back(each & mask);
    }
  }
  return edges;
}

/// Calls a function of two numbers of type @p t. Whatever is above a small one is garbage.
template <class Target>
std::uint64_t call(const compiled<Target> &c, const std::string &name, ir::type t, std::uint64_t a, std::uint64_t b) {
  using full = std::uint64_t;
  const unsigned bits = ir::integer_bits(t);
  const full garbage = bits == 64U ? 0U : 0xA5A5A5A5A5A5A5A5U << (bits < 8U ? 8U : bits); // a `bool` is a byte
  return c.template function<full(full, full)>(name)(a | garbage, b | garbage);
}

// Every operation in every size with values at the edges, against `eval`; the second operand is also a constant.
template <class Target> void check_integers_at_the_edges(const typename Target::options &options = {}) {
  const std::vector<std::string> binary{"add",  "sub",  "mul",  "umulh", "smulh", "udiv", "sdiv",
                                        "urem", "srem", "and",  "or",    "xor",   "shl",  "lshr",
                                        "ashr", "rotl", "rotr", "umin",  "umax",  "smin", "smax"};
  const std::vector<std::string> unary{"neg", "not", "clz", "ctz", "popcnt", "bswap"};
  for (const ir::type t : {ir::type::i1, ir::type::i8, ir::type::i16, ir::type::i32, ir::type::i64}) {
    const unsigned bits = ir::integer_bits(t);
    const std::vector<std::uint64_t> edges = edges_of(t);
    const std::string name = "i" + std::to_string(bits);
    std::string text = "profile kernel.1\n";
    const std::string parameters = "(%a: " + name + ", %b: " + name + ") -> i64 { ^e: %r = ";
    const std::string finish =
        t == ir::type::i64 ? std::string(" ret %r }\n") : std::string(" %w = zext.i64 %r ret %w }\n");
    for (const std::string &op : binary) {
      text += "func host @" + op + parameters + op + "." + name + " %a, %b" + finish;
      for (std::size_t k = 0; k < edges.size(); ++k) {
        const std::string number = std::to_string(edges.at(k));
        text +=
            "func host @" + op + "_r" + std::to_string(k) + parameters + op + "." + name + " %a, " + number + finish;
        text += "func host @" + op + "_l" + std::to_string(k) + parameters + op + "." + name + " " + number + ", %b" +
                finish;
      }
    }
    for (const std::string &op : unary) {
      if (op != "bswap" || bits >= 16U) {
        text += "func host @" + op + parameters + op + "." + name + " %a" + finish;
      }
    }
    const compiled<Target> c(text, options);
    for (std::size_t x = 0; x < edges.size(); ++x) {
      const std::uint64_t a = edges.at(x);
      for (std::size_t y = 0; y < edges.size(); ++y) {
        const std::uint64_t b = edges.at(y);
        for (std::size_t i = 0; i < binary.size(); ++i) {
          const std::string &op = binary.at(i);
          const std::uint64_t expected = ir::eval(static_cast<ir::int_op>(i), t, a, b);
          EXPECT_EQ(call<Target>(c, op, t, a, b), expected) << op << "." << name << " " << a << ", " << b;
          EXPECT_EQ(call<Target>(c, op + "_r" + std::to_string(y), t, a, 0), expected)
              << op << "." << name << " " << a << ", constant " << b;
          EXPECT_EQ(call<Target>(c, op + "_l" + std::to_string(x), t, 0, b), expected)
              << op << "." << name << " constant " << a << ", " << b;
        }
      }
      for (std::size_t i = 0; i < unary.size(); ++i) {
        if (unary.at(i) != "bswap" || bits >= 16U) {
          EXPECT_EQ(call<Target>(c, unary.at(i), t, a, 0), ir::eval(static_cast<ir::int_unary_op>(i), t, a))
              << unary.at(i) << "." << name << " " << a;
        }
      }
    }
  }
}

/// What a function gives that returns a number and a flag.
template <class Target>
ir::int_with_flag call_with_flag(const compiled<Target> &c, const std::string &name, std::uint64_t a, std::uint64_t b,
                                 bool carry) {
  const two_words r = c.template function<two_words(std::uint64_t, std::uint64_t, bool)>(name)(a, b, carry);
  EXPECT_LE(r.second, 1U) << name;
  return ir::int_with_flag{r.first, r.second != 0U};
}

// Every operation with a flag, and every comparison: as a number, for `select`, and to branch.
template <class Target> void check_flags_at_the_edges(const typename Target::options &options = {}) {
  const std::vector<std::string> flags{"sadd_overflow", "ssub_overflow", "smul_overflow",
                                       "umul_overflow", "add_carry",     "sub_borrow"};
  const std::vector<std::string> conditions{"eq", "ne", "ult", "ule", "ugt", "uge", "slt", "sle", "sgt", "sge"};
  for (const ir::type t : {ir::type::i1, ir::type::i8, ir::type::i16, ir::type::i32, ir::type::i64}) {
    const std::string name = "i" + std::to_string(ir::integer_bits(t));
    const std::vector<std::uint64_t> edges = edges_of(t);
    std::string text = "profile kernel.1\n";
    const std::string parameters = "(%a: " + name + ", %b: " + name + ", %c: i1) -> (i64, i64) { ^e: ";
    const std::string value = t == ir::type::i64 ? std::string("%r") : std::string("%v");
    const std::string widen = t == ir::type::i64 ? std::string() : std::string(" %v = zext.i64 %r");
    const std::string pick =
        t == ir::type::i64 ? std::string(" ret %d, 0") : std::string(" %w = zext.i64 %d ret %w, 0");
    // With a variable as the second operand, and with each constant.
    for (std::size_t k = 0; k <= edges.size(); ++k) {
      const bool constant = k < edges.size();
      const std::string suffix = constant ? "_" + std::to_string(k) : "";
      const std::string b = constant ? std::to_string(edges.at(k)) : "%b";
      for (std::size_t i = 0; i < flags.size(); ++i) {
        text += "func host @" + flags.at(i) + suffix + parameters;
        text += "%r, %o = " + flags.at(i) + "." + name + " %a, " + b + (i >= 4U ? ", %c" : "") + widen;
        text += " %f = zext.i64 %o ret " + value + ", %f }\n";
      }
      for (const std::string &op : conditions) {
        const std::string compares = "%r = icmp." + op + "." + name + " %a, " + b;
        text += "func host @" + op + suffix + parameters + compares;
        text += " %s = select.i64 %r, 1, 77 %f = zext.i64 %r ret %s, %f }\n";
        text += "func host @pick_" + op + suffix + parameters + compares;
        text += " %d = select." + name + " %r, %a, " + b + pick + " }\n";
        text += "func host @other_" + op + suffix + parameters + compares;
        text += " %d = select." + name + " %r, " + b + ", %a" + pick + " }\n";
        text += "func host @br_" + op + suffix + parameters + compares;
        text += " br_if %r, ^x, ^y ^x: ret 1, 1 ^y: ret 77, 0 }\n";
        text += "func host @opposite_" + op + suffix + parameters + compares;
        text += " br_if %r, ^x(1), ^y ^y: ret 77, 0 ^x(%k: i64): ret %k, 1 }\n";
      }
    }
    const compiled<Target> c(text, options);
    for (const std::uint64_t a : edges) {
      for (std::size_t k = 0; k < edges.size(); ++k) {
        const std::uint64_t b = edges.at(k);
        for (const std::string &suffix : {std::string(), "_" + std::to_string(k)}) {
          const std::string of = "." + name + suffix + " " + std::to_string(a) + ", " + std::to_string(b);
          for (std::size_t i = 0; i < flags.size(); ++i) {
            for (const bool carry : {false, true}) {
              const ir::int_with_flag expected = i == 4U   ? ir::eval_add_carry(t, a, b, carry)
                                                 : i == 5U ? ir::eval_sub_borrow(t, a, b, carry)
                                                           : ir::eval(static_cast<ir::overflow_op>(i), t, a, b);
              const ir::int_with_flag r = call_with_flag(c, flags.at(i) + suffix, a, b, carry);
              EXPECT_EQ(r.value, expected.value) << flags.at(i) << of << ", " << carry;
              EXPECT_EQ(r.flag, expected.flag) << flags.at(i) << of << ", " << carry;
            }
          }
          for (std::size_t i = 0; i < conditions.size(); ++i) {
            const bool expected = ir::eval(static_cast<ir::int_cond>(i), t, a, b);
            EXPECT_EQ(call_with_flag(c, "pick_" + conditions.at(i) + suffix, a, b, false).value, expected ? a : b)
                << conditions.at(i) << of;
            EXPECT_EQ(call_with_flag(c, "other_" + conditions.at(i) + suffix, a, b, false).value, expected ? b : a)
                << conditions.at(i) << of;
            for (const std::string &op : {conditions.at(i), "br_" + conditions.at(i), "opposite_" + conditions.at(i)}) {
              const ir::int_with_flag r = call_with_flag(c, op + suffix, a, b, false);
              EXPECT_EQ(r.flag, expected) << op << of;
              EXPECT_EQ(r.value, expected ? 1U : 77U) << op << of;
            }
          }
        }
      }
    }
  }
}

// Every conversion, and offsets of pointers with a sign.
template <class Target> void check_conversions(const typename Target::options &options = {}) {
  const std::vector<ir::type> types{ir::type::i1, ir::type::i8, ir::type::i16, ir::type::i32, ir::type::i64};
  const std::vector<std::string> conversions{"zext", "sext", "trunc"};
  std::string text = "profile kernel.1\n";
  for (const ir::type from : types) {
    const std::string a = "i" + std::to_string(ir::integer_bits(from));
    for (const ir::type to : types) {
      const std::string b = "i" + std::to_string(ir::integer_bits(to));
      const std::string finish =
          to == ir::type::i64 ? std::string(" ret %r }\n") : std::string(" %w = zext.i64 %r ret %w }\n");
      for (const std::string &op : conversions) {
        if (from != to && (op == "trunc") == (ir::integer_bits(from) > ir::integer_bits(to))) {
          text += "func host @" + op + "_" + a + "_" + b + "(%a: " + a + ") -> i64 { ^e: %r = " + op + "." + b + " %a" +
                  finish;
        }
      }
    }
    for (const std::string &op : {std::string("ptradd"), std::string("ptradd_s")}) {
      text += "func host @" + op + "_" + a + "(%p: ptr, %a: " + a + ") -> ptr { ^e: %r = " + op + " %p, %a ret %r }\n";
      for (const std::uint64_t each : edges_of(from)) {
        const std::string n = std::to_string(each);
        text += "func host @" + op + "_" + a + "_" + n + "(%p: ptr) -> ptr { ^e: %r = " + op + " %p, " + a + " " + n +
                " ret %r }\n";
      }
    }
  }
  const compiled<Target> c(text, options);
  using full = std::uint64_t;
  for (const ir::type from : types) {
    const std::string name = "i" + std::to_string(ir::integer_bits(from));
    for (const full a : edges_of(from)) {
      for (const ir::type to : types) {
        for (const std::string &op : conversions) {
          if (from != to && (op == "trunc") == (ir::integer_bits(from) > ir::integer_bits(to))) {
            const std::string function = op + "_" + name + "_i" + std::to_string(ir::integer_bits(to));
            const full expected = op == "sext"    ? ir::eval_sext(from, to, a)
                                  : op == "trunc" ? a & (~full{0} >> (64U - ir::integer_bits(to)))
                                                  : a;
            EXPECT_EQ(c.template function<full(full)>(function)(a), expected) << function << " " << a;
          }
        }
      }
      for (const std::string &op : {std::string("ptradd"), std::string("ptradd_s")}) {
        const std::string adds = op + "_" + name;
        const std::string adds_constant = adds + "_" + std::to_string(a);
        const full sum = 0x100000000U + (op == "ptradd" ? a : ir::eval_sext(from, ir::type::i64, a));
        EXPECT_EQ(c.template function<full(full, full)>(adds)(0x100000000U, a), sum) << adds << " " << a;
        EXPECT_EQ(c.template function<full(full)>(adds_constant)(0x100000000U), sum) << adds << " " << a;
      }
    }
  }
}

// 40 values go around in a loop: far more than there are registers, and more than are moved directly.
template <class Target> void check_many_block_parameters() {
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
  const compiled<Target> c(text);
  for (const unsigned n : {1U, 2U, 39U, 100U}) {
    std::uint64_t expected = 0;
    for (unsigned i = 0; i < 40U; ++i) {
      const std::uint64_t x = (i + n - 1U) % 40U;
      expected = expected * 3U + x * x;
    }
    EXPECT_EQ(c.template function<std::uint64_t(std::uint64_t)>("f")(n), expected);
  }
}

// C++ says nothing about the bits above a small argument. This caller puts garbage there.
template <class Target> void check_garbage_above_arguments() {
  const compiled<Target> c(R"(profile kernel.1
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
  const auto f = c.template function<full(full, full, full, full, full, full, full, full)>("f");
  const full garbage = 0xABCDEF0100000000U;
  EXPECT_EQ(f(garbage | 1U, garbage | 0x50002U, garbage | 0x704U, 8, garbage | 16U, garbage | 0x90020U, garbage | 64U,
              garbage | 0x7780U),
            0xFFU);
}

// Every argument arrives, also those on the stack: from C++, to an internal function, and in a tail call.
template <class Target> void check_many_arguments() {
  const std::string types = "%a0: i64, %a1: i64, %a2: i64, %a3: i64, %a4: i64, %a5: i64, %a6: i64, %a7: i64, "
                            "%a8: i64, %a9: i64, %a10: i64, %a11: i64";
  std::string text = "profile kernel.1\nfunc host @f(" + types + ") -> i64 { ^e: %r = call @g(%a11, %a10, %a9, %a8, " +
                     "%a7, %a6, %a5, %a4, %a3, %a2, %a1, %a0) ret %r }\nfunc @g(" + types +
                     ") -> i64 { ^e: tail_call @h(%a1, %a2, %a3, %a4, %a5, %a6, %a7, %a8, %a9, %a10, %a11, %a0) }\n" +
                     "func @h(" + types + ") -> i64 { ^e: %s0 = add.i64 0, %a0\n";
  for (int i = 1; i < 12; ++i) {
    const std::string n = std::to_string(i);
    text +=
        "%m" + n + " = mul.i64 %s" + std::to_string(i - 1) + ", 16 %s" + n + " = add.i64 %m" + n + ", %a" + n + "\n";
  }
  text += "ret %s11 }";
  const compiled<Target> c(text);
  using full = std::uint64_t;
  const auto f = c.template function<full(full, full, full, full, full, full, full, full, full, full, full, full)>("f");
  EXPECT_EQ(f(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12), 0xBA987654321CU);
}

// More values at once than fit a frame that every instruction reaches.
template <class Target> void check_large_frames() {
  for (const int count : {200, 253, 256, 300, 600}) {
    std::string text = "profile kernel.1\nexternal @mix(i32, i64) -> i64\nfunc host @f(%a: i64) -> i64 {\n^e:\n";
    std::string sums = "%s0 = add.i64 %c, 0\n";
    std::uint64_t expected = mix(1, 5);
    for (int i = 0; i < count; ++i) {
      const std::string n = std::to_string(i);
      text += "%x" + n + " = mul.i64 %a, " + std::to_string(i + 3) + "\n";
      sums +=
          "%m" + n + " = mul.i64 %s" + n + ", 3 %s" + std::to_string(i + 1) + " = add.i64 %m" + n + ", %x" + n + "\n";
      expected = expected * 3U + 5U * (static_cast<std::uint64_t>(i) + 3U);
    }
    text += "%c = call @mix(1, %a)\n" + sums + "ret %s" + std::to_string(count) + " }";
    const compiled<Target> c(text);
    EXPECT_EQ(c.template function<std::uint64_t(std::uint64_t)>("f")(5), expected) << count;
  }
}

// Offsets on both sides of what instructions reach, in every size.
template <class Target> void check_offsets() {
  constexpr int middle = 100000;
  const std::vector<int> offsets{0,     1,     8,     255,   256,   2040,  2047,   2048,  2049, 4095,
                                 4096,  6144,  32760, 32768, 65535, 90000, -1,     -255,  -256, -257,
                                 -2048, -2049, -4095, -4096, -4097, -6144, -65536, -90000};
  for (const ir::type t : {ir::type::i8, ir::type::i16, ir::type::i32, ir::type::i64}) {
    const std::string name = "i" + std::to_string(ir::integer_bits(t));
    const std::uint64_t mask = ~std::uint64_t{0} >> (64U - ir::integer_bits(t));
    std::string text = "profile kernel.1\nregion @mem\n";
    for (const int offset : offsets) {
      const std::string at = "%p + " + std::to_string(offset);
      const std::string n = "_" + std::to_string(offset + middle);
      text += "func host @load" + n + "(%p: ptr) -> " + name + " { ^e: %r = load." + name + " @mem, " + at +
              ", le ret %r }\n";
      text += "func host @store" + n + "(%p: ptr, %v: " + name + ") { ^e: store." + name + " @mem, %v, " + at +
              ", le ret }\n";
    }
    const compiled<Target> c(text);
    std::vector<unsigned char> bytes(2U * static_cast<std::size_t>(middle));
    const reloco::span<unsigned char> all(bytes);
    std::uint64_t value = 0x9E3779B97F4A7C15U;
    for (const int offset : offsets) {
      const std::string n = "_" + std::to_string(offset + middle);
      const std::string store = "store" + n;
      const std::string load = "load" + n;
      value = value * 3U + 1U;
      void *const p = all.subspan(static_cast<std::size_t>(middle)).data();
      c.template function<void(void *, std::uint64_t)>(store)(p, value & mask);
      EXPECT_EQ(c.template function<std::uint64_t(void *)>(load)(p) & mask, value & mask) << name << " " << offset;
      std::uint64_t found = 0;
      for (unsigned i = 0; i < ir::integer_bits(t) / 8U; ++i) {
        found |= std::uint64_t{bytes.at(static_cast<std::size_t>(middle + offset) + i)} << 8U * i;
      }
      EXPECT_EQ(found, value & mask) << name << " " << offset;
    }
  }
}

// With each number of registers to save and of words in the frame.
template <class Target> void check_calls() {
  for (int kept = 0; kept < 30; ++kept) {
    std::string text = "profile kernel.1\nexternal @misaligned() -> i16\nfunc host @f(%a: i32) -> i32 {\n^e:\n";
    std::string sums = "%s0 = zext.i32 %r\n";
    for (int i = 0; i < kept; ++i) {
      const std::string n = std::to_string(i);
      text += "%x" + n + " = mul.i32 %a, " + std::to_string(i + 3) + "\n";
      sums += "%s" + std::to_string(i + 1) + " = add.i32 %s" + n + ", %x" + n + "\n";
    }
    text += "%r = call @misaligned()\n" + sums + "ret %s" + std::to_string(kept) + " }";
    const compiled<Target> c(text);
    EXPECT_EQ(c.template function<std::uint32_t(std::uint32_t)>("f")(0), 0U) << kept;
  }
}

// Tables and comparisons, with the same block for all cases, for which moves are needed, and with one for each.
template <class Target> void check_switches(const typename Target::options &options = {}) {
  std::vector<std::vector<std::uint64_t>> sets{
      {}, {0}, {5}, {0, 1}, {3, 4, 5}, {0, 1, 2, 3, 4, 5, 6}, {2, 3, 4, 5, 6, 7}, {10, 11, 12, 13, 15, 16, 20, 21, 90}};
  std::vector<std::uint64_t> every;
  std::vector<std::uint64_t> last;
  std::vector<std::uint64_t> far;
  for (std::uint64_t i = 0; i < 256U; ++i) {
    every.push_back(i);
    last.push_back(~std::uint64_t{0} - 255U + i);
    far.push_back(i * i * i * 0x10001U);
  }
  sets.push_back(every);
  sets.push_back(last);
  sets.push_back(far);
  std::vector<std::uint64_t> many;
  for (std::uint64_t i = 0; i < 700U; ++i) {
    many.push_back(0x7FFFFF00U + i * (1U + i / 600U));
  }
  sets.push_back(many);
  for (const ir::type t : {ir::type::i1, ir::type::i8, ir::type::i16, ir::type::i32, ir::type::i64}) {
    const std::string name = "i" + std::to_string(ir::integer_bits(t));
    const std::uint64_t mask = ~std::uint64_t{0} >> (64U - ir::integer_bits(t));
    for (const std::vector<std::uint64_t> &set : sets) {
      std::set<std::uint64_t> ascending;
      for (const std::uint64_t each : set) {
        ascending.insert(each & mask);
      }
      std::string moves;
      std::string jumps;
      std::string blocks;
      std::uint64_t index = 0;
      for (const std::uint64_t each : ascending) {
        const std::string i = std::to_string(index++);
        const std::string before = moves.empty() ? std::string() : std::string(", ");
        moves += before + std::to_string(each) + ": ^end(" + i + ")";
        jumps += before + std::to_string(each) + ": ^at" + i;
        blocks += "^at" + i + ": ret " + i + "\n";
      }
      const std::string head = "(%v: " + name + ") -> i64 { ^e: switch." + name + " %v, [";
      const std::string same = t == ir::type::i64 ? std::string("add.i64 %v, 0") : std::string("zext.i64 %v");
      const std::string text = "profile kernel.1\nfunc host @moves" + head + moves +
                               "], ^end(9999) ^end(%r: i64): ret %r }\nfunc host @keeps" + head + moves +
                               "], ^end(9999) ^end(%r: i64): %w = " + same +
                               " %x = xor.i64 %r, %w ret %x }\nfunc host @jumps" + head + jumps + "], ^other\n" +
                               blocks + "^other: ret 9999 }\n";
      const compiled<Target> c(text, options);
      std::set<std::uint64_t> values;
      for (const std::uint64_t each : edges_of(t)) {
        values.insert(each);
      }
      for (const std::uint64_t each : ascending) {
        values.insert({each, (each + 1U) & mask, (each - 1U) & mask, (each + 256U) & mask, each ^ (mask >> 1U) ^ mask});
      }
      for (const std::uint64_t each : values) {
        const auto found = ascending.find(each);
        const auto expected =
            found == ascending.end() ? 9999U : static_cast<std::uint64_t>(std::distance(ascending.begin(), found));
        ASSERT_EQ(call(c, "moves", t, each, 0), expected) << name << " " << each << " of " << set.size();
        ASSERT_EQ(call(c, "keeps", t, each, 0), expected ^ each) << name << " " << each << " of " << set.size();
        ASSERT_EQ(call(c, "jumps", t, each, 0), expected) << name << " " << each << " of " << set.size();
      }
    }
  }
}

// As an interpreter would have it: the targets are before the table.
template <class Target> void check_dispatch() {
  const compiled<Target> c(R"(profile kernel.1
region @code readonly
func host @run(%pc: ptr, %x: i64) -> i64 {
^entry:
  br ^next(%pc, %x)
^next(%at: ptr, %a: i64):
  %op = load.i8 @code, %at
  %after = ptradd %at, i32 1
  switch.i8 %op, [0: ^zero, 1: ^double, 2: ^more, 3: ^square, 4: ^skip, 5: ^stop], ^bad
^zero: br ^next(%after, 0)
^double: %d = add.i64 %a, %a br ^next(%after, %d)
^more: %m = add.i64 %a, 1 br ^next(%after, %m)
^square: %s = mul.i64 %a, %a br ^next(%after, %s)
^skip: %over = ptradd %after, i32 1 br ^next(%over, %a)
^stop: ret %a
^bad: ret -1
})");
  std::vector<unsigned char> program{1, 2, 3, 4, 0, 2, 1, 5};
  using run = std::uint64_t(void *, std::uint64_t);
  EXPECT_EQ(c.template function<run>("run")(program.data(), 3), 100U);
  program.at(1) = 6;
  EXPECT_EQ(c.template function<run>("run")(program.data(), 3), ~std::uint64_t{0});
}

// Some entries of the table go straight back to a block before it.
template <class Target> void check_dispatch_in_memory() {
  const compiled<Target> c(R"(profile kernel.1
region @m
func host @run(%p: ptr) -> i32 {
^entry:
  br ^next
^next:
  %at = load.i32 @m, %p
  %after = add.i32 %at, 1
  store.i32 @m, %after, %p
  %here = ptradd %p, %at
  %op = load.i8 @m, %here + 8
  switch.i8 %op, [0: ^next, 1: ^add, 2: ^next, 3: ^double, 4: ^next, 5: ^stop], ^next
^add:
  %a = load.i32 @m, %p + 4
  %b = add.i32 %a, 1
  store.i32 @m, %b, %p + 4
  br ^next
^double:
  %d = load.i32 @m, %p + 4
  %e = add.i32 %d, %d
  store.i32 @m, %e, %p + 4
  br ^next
^stop:
  %r = load.i32 @m, %p + 4
  ret %r
})");
  std::vector<unsigned char> state{0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 3, 2, 1, 4, 99, 3, 0, 5};
  EXPECT_EQ(c.template function<std::uint32_t(void *)>("run")(state.data()), 6U);
}

/// Where a function of generated code, or of C++, can be called: what the code expects in a `ptr`.
template <class F> std::uint64_t address_of(F *f) {
  std::uint64_t at = 0;
  RELOCO_UNSAFE("only the number counts") { at = reinterpret_cast<std::uintptr_t>(f); }
  return at;
}

/// Each call through an address does what the same call by name does, with 0 to 12 arguments of two sizes, and with
/// few and many values that are needed after it.
template <class Target> void check_indirect_calls() {
  for (unsigned count = 0; count <= 12U; ++count) {
    std::string parameters;
    std::string passed; // in another order, so that arguments of a tail call change places
    std::string mixed;
    std::string sum = "%s0 = xor.i64 77, 5\n";
    for (unsigned i = 0; i < count; ++i) {
      const std::string n = std::to_string(i);
      const bool is_long = i % 3U != 1U;
      const unsigned other = i % 3U == 1U ? i : (i + 3U < count ? i + 3U : i % 3U);
      const std::string comma = i == 0U ? std::string() : std::string(", ");
      parameters += ", %a" + n + (is_long ? std::string(": i64") : std::string(": i32"));
      passed += comma + "%a" + std::to_string(other);
      mixed += comma + (is_long ? std::string("%x") : std::string("%y")) + std::to_string(i % 5U);
      sum += "%w" + n + (is_long ? std::string(" = add.i64 0, %a") : std::string(" = zext.i64 %a")) + n + "\n";
      sum += "%m" + n + " = mul.i64 %s" + n + ", 1000003\n";
      sum += "%s" + std::to_string(i + 1U) + " = xor.i64 %m" + n + ", %w" + n + "\n";
    }
    const std::string own = parameters.empty() ? std::string() : parameters.substr(2);
    for (const unsigned kept : {0U, 4U, 14U}) {
      std::string start = "^e:\n%g = load.ptr @t, %t\n%h = load.ptr @t, %t + 8\n";
      for (unsigned i = 0; i < (kept < 5U ? 5U : kept); ++i) {
        const std::string n = std::to_string(i);
        start += "%x" + n + " = mul.i64 %v, " + std::to_string(2U * i + 3U) + "\n%y" + n + " = trunc.i32 %x" + n + "\n";
      }
      std::string end = "%z0 = add.i64 %r, %q\n";
      for (unsigned i = 0; i < kept; ++i) {
        const std::string n = std::to_string(i);
        end += "%z" + std::to_string(i + 1U) + " = add.i64 %z" + n + ", %x" + n + "\n";
      }
      end += "ret %z" + std::to_string(kept) + " }\n";
      const std::string comma = count == 0U ? std::string() : std::string(", ");
      std::string text = "profile kernel.1\nregion @t\n";
      text += "func @like(" + own + ") -> i64 { ^e:\n" + sum + "ret %s" + std::to_string(count) + " }\n";
      text += "func @by_name(%to: ptr" + parameters + ") -> i64 { ^e: tail_call @like(" + passed + ") }\n";
      text +=
          "func @by_address(%to: ptr" + parameters + ") -> i64 { ^e: tail_call_indirect @like, %to(" + passed + ") }\n";
      text += "link @to_like = @like\n";
      text += "func @by_link(%to: ptr" + parameters + ") -> i64 { ^e: tail_call @to_like(" + passed + ") }\n";
      text += "func host @linked(%t: ptr, %v: i64) -> i64 {\n" + start + "%r = call @to_like(" + mixed +
              ")\n%q = call @by_link(%g" + comma + mixed + ")\n" + end;
      text += "func host @direct(%t: ptr, %v: i64) -> i64 {\n" + start + "%r = call @like(" + mixed +
              ")\n%q = call @by_name(%g" + comma + mixed + ")\n" + end;
      text += "func host @indirect(%t: ptr, %v: i64) -> i64 {\n" + start + "%r = call_indirect @like, %g(" + mixed +
              ")\n%q = call_indirect @by_address, %h(%g" + comma + mixed + ")\n" + end;
      const compiled<Target> c(text);
      using type = std::uint64_t(void *, std::uint64_t);
      std::vector<std::uint64_t> table{address_of(c.template function<void()>("like")),
                                       address_of(c.template function<void()>("by_address"))};
      for (const std::uint64_t v : {std::uint64_t{1}, std::uint64_t{0x123456789ABCDEF}}) {
        ASSERT_EQ(c.template function<type>("indirect")(table.data(), v),
                  c.template function<type>("direct")(table.data(), v))
            << count << " arguments, " << kept << " kept";
        ASSERT_EQ(c.template function<type>("linked")(table.data(), v),
                  c.template function<type>("direct")(table.data(), v))
            << count << " arguments, " << kept << " kept, by a link";
      }
    }
  }
}

/// Functions of C++, whose names are only used for how they are called: they have no address when code is placed.
template <class Target> void check_indirect_externals() {
  const std::string start = "(%t: ptr, %a: i64, %b: i32) -> i64 {\n^e:\n%c = trunc.i16 %b\n%d = trunc.i8 %a\n"
                            "%e = icmp.ult.i32 %b, 9\n%m = load.ptr @t, %t\n%n = load.ptr @t, %t + 8\n"
                            "%o = load.ptr @t, %t + 16\n";
  const std::string end = "%s = zext.i64 %r\n%u = zext.i64 %l\n%v = add.i64 %h, %s\n%w = mul.i64 %v, %i\n"
                          "%x = add.i64 %w, %u ret %x }\n";
  const std::string arguments = "(%a, %b, %c, %d, %e, 5, %a, %b, 6)\n";
  const std::string text =
      "profile kernel.1\nregion @t\nexternal @mix(i32, i64) -> i64\nexternal @garbage(i32) -> i16\n"
      "external @many(i64, i32, i16, i8, i1, i64, i64, i32, i64) -> (i64, i32)\n"
      "external @like_mix(i32, i64) -> i64\nexternal @like_garbage(i32) -> i16\n"
      "external @like_many(i64, i32, i16, i8, i1, i64, i64, i32, i64) -> (i64, i32)\n"
      "func host @direct" +
      start + "%h, %r = call @many" + arguments + "%i = call @mix(%b, %a)\n%l = call @garbage(%b)\n" + end +
      "func host @indirect" + start + "%h, %r = call_indirect @like_many, %n" + arguments +
      "%i = call_indirect @like_mix, %m(%b, %a)\n%l = call_indirect @like_garbage, %o(%b)\n" + end;
  const compiled<Target> c(text);
  using type = std::uint64_t(void *, std::uint64_t, std::uint32_t);
  std::vector<std::uint64_t> table{address_of(mix), address_of(many), address_of(garbage)};
  for (const std::uint32_t b : {3U, 0x89ABCDEFU}) {
    EXPECT_EQ(c.template function<type>("indirect")(table.data(), 0x123456789ABCDEF, b),
              c.template function<type>("direct")(table.data(), 0x123456789ABCDEF, b));
  }
}

struct slot_size {
  std::uint32_t size = 0;
  std::uint32_t alignment = 0;
};

/// Slots of many sizes, each filled with something else, before and after calls, a slow block, and with few and many
/// values that are kept. The @p large one is before most others.
template <class Target>
void check_stack_slots(std::uint32_t large, std::uint32_t most_alignment,
                       const typename Target::options &options = {}) {
  const std::vector<slot_size> slots{{1, 1},  {3, 1}, {8, most_alignment}, {large, 4}, {2, 2}, {17, 8},
                                     {24, 8}, {1, 1}, {4, most_alignment}, {5, 4}};
  for (const unsigned kept : {0U, 1U, 5U, 16U}) {
    std::string text = "profile kernel.1\nregion @s\nexternal @fill(ptr, i32, i32)\n"
                       "external @differing(ptr, i32, i32) -> i32\n"
                       "func @inner(%n: i32) -> i32 {\n^e:\n  %own = stack_slot 32, align 8\n"
                       "  call @fill(%own, 32, %n)\n  %r = call @differing(%own, 32, %n)\n  ret %r\n}\n"
                       "func host @f(%v: i32, %c: i1) -> i32 {\n^e:\n";
    std::string fills;
    std::string checks = "%sum0 = or.i32 %inner, %slow\n";
    std::vector<std::string> found;
    for (unsigned i = 0; i < kept; ++i) {
      const std::string n = std::to_string(i);
      fills += "%k" + n + " = mul.i32 %v, " + std::to_string(i + 3U) + "\n";
      checks += "%l" + n + " = mul.i32 %v, " + std::to_string(i + 3U) + "\n";
      checks += "%m" + n + " = xor.i32 %k" + n + ", %l" + n + "\n";
    }
    for (std::size_t i = 0; i < slots.size(); ++i) {
      const std::string n = std::to_string(i);
      const std::string size = std::to_string(slots.at(i).size);
      const std::string alignment = std::to_string(slots.at(i).alignment);
      text += "%s" + n + " = stack_slot " + size + ", align " + alignment + "\n";
      fills += "call @fill(%s" + n + ", " + size + ", " + std::to_string(i + 40U) + ")\n";
      checks += "%d" + n + " = call @differing(%s" + n + ", " + size + ", " + std::to_string(i + 40U) + ")\n";
      checks += "%a" + n + " = ptrtoint.i32 %s" + n + "\n%b" + n + " = and.i32 %a" + n + ", " +
                std::to_string(slots.at(i).alignment - 1U) + "\n";
    }
    for (std::size_t i = 0; i < slots.size(); ++i) {
      const std::string n = std::to_string(i);
      found.push_back("%d" + n);
      found.push_back("%b" + n);
    }
    for (unsigned i = 0; i < kept; ++i) {
      const std::string n = std::to_string(i);
      found.push_back("%m" + n);
    }
    for (std::size_t i = 0; i < found.size(); ++i) {
      checks += "%sum" + std::to_string(i + 1U) + " = or.i32 %sum" + std::to_string(i) + ", " + found.at(i) + "\n";
    }
    text += fills + "%inner = call @inner(%v)\n%slow = detour.i32 %c, 0, ^rare(%v, %s1)\n" + checks + "ret %sum" +
            std::to_string(found.size()) +
            "\nslow ^rare(%x: i32, %at: ptr) -> i32:\n%y = call @differing(%at, 3, 41)\n" + "resume %y\n}\n";
    const compiled<Target> c(text, options);
    for (const bool fast : {true, false}) {
      EXPECT_EQ(c.template function<std::uint32_t(std::uint32_t, bool)>("f")(12345, fast), 0U) << kept;
    }
  }
  // Without calls, and with nothing between the slot and what the function has to restore or return to.
  for (std::uint32_t size = 1; size <= 40U; ++size) {
    const std::string last = std::to_string(size - 1U);
    const std::string text = "profile kernel.1\nregion @s\nfunc host @f(%v: i8) -> i32 { ^e: %s = stack_slot " +
                             std::to_string(size) + ", align " + std::to_string(most_alignment) +
                             " store.i8 @s, %v, %s store.i8 @s, %v, %s + " + last + " %a = load.i8 @s, %s + " + last +
                             " %b = ptrtoint.i32 %s %c = and.i32 %b, " + std::to_string(most_alignment - 1U) +
                             " %d = zext.i32 %a %r = add.i32 %c, %d ret %r }";
    const compiled<Target> c(text, options);
    EXPECT_EQ(c.template function<std::uint32_t(std::uint8_t)>("f")(0xEE), 0xEEU) << size;
  }
}

/// A result that does not fit into registers, addresses as numbers, and a pointer into the frame of a caller.
template <class Target> void check_results_in_memory() {
  const compiled<Target> c(R"(profile kernel.1
region @s
func @three(%to: ptr, %v: i64) {
^e:
  store.i64 @s, %v, %to
  %w = mul.i64 %v, 3
  store.i64 @s, %w, %to + 8
  %x = trunc.i8 %w
  store.i8 @s, %x, %to + 16
  ret
}
func host @f(%v: i64) -> i64 {
^e:
  %r = stack_slot 17, align 8
  call @three(%r, %v)
  %a = load.i64 @s, %r
  %number = ptrtoint.i64 %r
  %next = add.i64 %number, 8
  %there = inttoptr %next
  %b = load.i64 @s, %there
  %c = load.i8 @s, %r + 16
  %d = zext.i64 %c
  %e = xor.i64 %a, %b
  %g = add.i64 %e, %d
  ret %g
}
func host @low(%p: ptr) -> i64 { ^e: %x = ptrtoint.i8 %p %y = zext.i64 %x ret %y }
func host @odd(%p: ptr) -> i64 { ^e: %x = ptrtoint.i1 %p %y = zext.i64 %x ret %y }
func host @half(%p: ptr) -> i32 { ^e: %x = ptrtoint.i32 %p ret %x }
func host @from_byte(%n: i8) -> ptr { ^e: %x = inttoptr %n ret %x }
func host @from_half(%n: i32) -> ptr { ^e: %y = add.i32 %n, 1 %x = inttoptr %y ret %x }
)");
  const std::uint64_t v = 0xFEDCBA9876543210U;
  EXPECT_EQ(c.template function<std::uint64_t(std::uint64_t)>("f")(v), (v ^ v * 3U) + (v * 3U & 0xFFU));
  const auto p = static_cast<std::uintptr_t>(0x87654321FEDCBA99U);
  EXPECT_EQ(c.template function<std::uint64_t(std::uintptr_t)>("low")(p), 0x99U);
  EXPECT_EQ(c.template function<std::uint64_t(std::uintptr_t)>("odd")(p), 1U);
  EXPECT_EQ(c.template function<std::uint64_t(std::uintptr_t)>("odd")(p - 1U), 0U);
  EXPECT_EQ(c.template function<std::uint32_t(std::uintptr_t)>("half")(p), 0xFEDCBA99U);
  EXPECT_EQ(c.template function<std::uintptr_t(std::uint8_t)>("from_byte")(0xF1), 0xF1U);
  EXPECT_EQ(c.template function<std::uintptr_t(std::uint32_t)>("from_half")(0xFFFFFFF0U), 0xFFFFFFF1U);
}

/// Two pieces of code that are placed one after the other, and then lead to each other, as a recompiler has them.
template <class Target> void check_links() {
  const std::string text = R"(profile kernel.1
link @next = @not_yet
link @other = @not_yet
func @block(%n: i32, %sum: i64) -> i64 {
^e:
  %more = icmp.ne.i32 %n, 0
  br_if %more, ^on, ^done
^on:
  %wide = zext.i64 %n
  %sum2 = add.i64 %sum, %wide
  %n2 = sub.i32 %n, 1
  tail_call @next(%n2, %sum2)
^done:
  ret %sum
}
func @not_yet(%n: i32, %sum: i64) -> i64 {
^e:
  %r = or.i64 %sum, 0x8000000000000000
  ret %r
}
func host @run(%n: i32) -> i64 { ^e: %r = call @block(%n, 0) ret %r }
link @three = @split
func @split(%n: i32) -> (i32, i32, i32) { ^e: %a = mul.i32 %n, 3 %b = mul.i32 %n, 5 ret %a, %b, %n }
func host @sum(%n: i32) -> i32 {
^e:
  %a, %b, %c = call @three(%n)
  %d = sub.i32 %b, %a
  %s = mul.i32 %d, %c
  ret %s
}
func host @run_other(%n: i32) -> i64 { ^e: %r = call @other(%n, 5) ret %r })";
  compiled<Target> a(text);
  compiled<Target> b(text);
  const auto run = [](const compiled<Target> &c, const char *RELOCO_STATIC_STR name, std::uint32_t n) {
    return c.template function<std::uint64_t(std::uint32_t)>(name)(n);
  };
  constexpr std::uint64_t mark = std::uint64_t{1} << 63U;
  constexpr std::uint32_t rounds = 1000000;
  constexpr std::uint64_t all = std::uint64_t{rounds} * (rounds + 1U) / 2U;
  EXPECT_EQ(run(a, "run", 0), 0U);
  EXPECT_EQ(run(a, "run", rounds), mark | rounds);
  EXPECT_EQ(a.template function<std::uint32_t(std::uint32_t)>("sum")(7), 98U); // more results than C++ has
  EXPECT_TRUE(a.link("next", b.at("block")));
  EXPECT_EQ(run(a, "run", rounds), mark | (std::uint64_t{rounds} * 2U - 1U));
  EXPECT_TRUE(b.link("next", a.at("block")));
  EXPECT_EQ(run(a, "run", rounds), all); // and the stack does not grow
  EXPECT_EQ(run(b, "run", rounds), all);
  EXPECT_EQ(run(a, "run_other", 9), mark | 5U); // each link is another one
  EXPECT_TRUE(b.link("next", 0));               // back to the resolver
  EXPECT_EQ(run(a, "run", rounds), mark | (std::uint64_t{rounds} * 2U - 1U));
  EXPECT_FALSE(a.link("block", b.at("block")));
  EXPECT_FALSE(a.link("block", 0));
}

/// Code that runs until another thread makes its link lead elsewhere.
template <class Target> void check_link_while_running() {
  compiled<Target> c(R"(profile kernel.1
region @m
link @next = @again
func @again(%started: ptr, %n: i32) -> i32 {
^e:
  store.i32 @m, 1, %started, volatile
  %m = add.i32 %n, 1
  tail_call @next(%started, %m)
}
func @stop(%started: ptr, %n: i32) -> i32 { ^e: %r = or.i32 %n, 1 ret %r }
func host @run(%started: ptr) -> i32 { ^e: %r = call @again(%started, 0) ret %r })");
  std::atomic<std::uint32_t> started{0};
  std::uint32_t result = 0;
  const auto run = c.template function<std::uint32_t(void *)>("run");
  const auto done = reloco::scope([&](reloco::thread_scope &threads) {
    const auto other = threads.spawn([&] { result = run(&started); });
    EXPECT_TRUE(other.has_value());
    while (other && started.load() == 0U) {
      std::this_thread::yield();
    }
    EXPECT_TRUE(c.link("next", c.at("stop"))); // or this does not end
  });
  EXPECT_TRUE(done.has_value());
  EXPECT_NE(result, 0U);
}

/// An interpreter without a loop: each operation goes to the next by its address, and the stack does not grow.
template <class Target> void check_threaded_code() {
  const compiled<Target> c(R"(profile kernel.1
region @code readonly
region @table readonly
func host @run(%pc: ptr, %table: ptr, %n: i32) -> i32 {
^e:
  %r = call @add(%pc, %table, %n, 0)
  ret %r
}
func @add(%pc: ptr, %table: ptr, %n: i32, %sum: i32) -> i32 {
^e:
  %sum2 = add.i32 %sum, %n
  %op = load.i8 @code, %pc
  %pc2 = ptradd %pc, i32 1
  %offset = zext.i32 %op
  %at = shl.i32 %offset, 3
  %entry = ptradd %table, %at
  %next = load.ptr @table, %entry
  tail_call_indirect @add, %next(%pc2, %table, %n, %sum2)
}
func @again(%pc: ptr, %table: ptr, %n: i32, %sum: i32) -> i32 {
^e:
  %n2 = sub.i32 %n, 1
  %more = icmp.ne.i32 %n2, 0
  %to = load.ptr @table, %table
  %end = load.ptr @table, %table + 16
  %next = select.ptr %more, %to, %end
  %back = ptradd_s %pc, i32 -2
  tail_call_indirect @add, %next(%back, %table, %n2, %sum)
}
func @stop(%pc: ptr, %table: ptr, %n: i32, %sum: i32) -> i32 {
^e:
  ret %sum
})");
  std::vector<unsigned char> code{0, 1, 2};
  std::vector<std::uint64_t> table{address_of(c.template function<void()>("add")),
                                   address_of(c.template function<void()>("again")),
                                   address_of(c.template function<void()>("stop"))};
  std::uint32_t expected = 0; // `add` runs twice in a round: from the table's first entry, and from `again` or `run`
  for (std::uint32_t n = 1000000; n > 0U; --n) {
    expected += 2U * n;
  }
  EXPECT_EQ(
      c.template function<std::uint32_t(void *, void *, std::uint32_t)>("run")(code.data(), table.data(), 1000000),
      expected);
}

// The addresses of the externals are far from most calls.
template <class Target> void check_long_function() {
  std::string text = "profile kernel.1\nexternal @mix(i32, i64) -> i64\nfunc host @f(%x0: i64) -> i64 {\n^e:\n";
  std::uint64_t expected = 5;
  for (std::uint32_t i = 0; i < 1500; ++i) {
    const std::string next = std::to_string(i + 1U);
    text += "%x" + next + " = call @mix(" + std::to_string(i) + ", %x" + std::to_string(i) + ")\n";
    expected = mix(i, expected);
  }
  text += "ret %x1500 }";
  const compiled<Target> c(text);
  EXPECT_EQ(c.template function<std::uint64_t(std::uint64_t)>("f")(5), expected);
}

/// Functions that a builder has made from variables, before any optimization.
template <class Target> void check_variables(std::uint32_t most) {
  const seeds chosen = seeds_to_test(most);
  for (std::uint32_t i = 0; i < chosen.count; ++i) {
    const std::uint32_t seed = chosen.first + i;
    const variable_program program(seed);
    ir::module m = ir::module::try_create(reloco::default_allocator(), ir::profiles::kernel_1).value();
    ASSERT_STREQ(program.build(m, seed), "fine") << "seed " << seed;
    const compiled<Target> c(std::move(m));
    const auto f =
        c.template function<std::uint64_t(unsigned char *, std::uint64_t, std::uint64_t, std::uint64_t)>("f");
    random_inputs inputs(seed);
    std::mt19937_64 random(seed);
    for (int round = 0; round < 6; ++round) {
      const std::uint64_t a = random();
      const std::uint64_t b = random() % 8U;
      const std::uint64_t d = random() % 3U;
      const std::vector<std::uint64_t> arguments{a, b, d};
      inputs.next();
      memory here = inputs.bytes();
      memory there = here;
      ASSERT_EQ(f(here.data(), a, b, d), program.run(arguments, there)) << "seed " << seed << ", round " << round;
      ASSERT_EQ(here, there) << "seed " << seed << ", round " << round;
    }
  }
}

/// Atomic accesses in the memory `bytes`, each at the place @p at. What is beside it must not change.
struct atomic_memory {
  alignas(16) reloco::array<unsigned char, 32> bytes{};

  void put(std::size_t at, unsigned size, std::uint64_t n) {
    for (std::size_t i = 0; i < bytes.size(); ++i) {
      bytes[i] = static_cast<unsigned char>(0x81U + i * 3U);
    }
    for (std::size_t i = 0; i < size; ++i) {
      bytes[at + i] = static_cast<unsigned char>(n >> (8U * i));
    }
  }
  bool operator==(const atomic_memory &o) const { return bytes == o.bytes; }
};

/// Every atomic operation in every size with values at the edges. There are only orders of memory where there are more
/// threads, but each is another code.
template <class Target> void check_atomics(const typename Target::options &options = {}, bool with_long = true) {
  using change = void(unsigned char *, std::uint64_t, std::uint64_t, two_words *);
  const std::vector<std::string> changes{"add", "and", "or", "xor", "xchg", "umin", "umax", "smin", "smax"};
  const std::vector<ir::int_op> does{ir::int_op::add,  ir::int_op::and_, ir::int_op::or_,
                                     ir::int_op::xor_, ir::int_op::add,  ir::int_op::umin,
                                     ir::int_op::umax, ir::int_op::smin, ir::int_op::smax};
  const std::vector<std::string> orders{"relaxed", "acquire", "release", "acq_rel", "seq_cst"};
  for (const ir::type t : {ir::type::i8, ir::type::i16, ir::type::i32, ir::type::i64}) {
    if (t == ir::type::i64 && !with_long) {
      continue;
    }
    const unsigned size = ir::integer_bits(t) / 8U;
    const std::string name = "i" + std::to_string(ir::integer_bits(t));
    const std::string cut = t == ir::type::i64 ? " %a = or.i64 %x, 0 %b = or.i64 %y, 0\n"
                                               : " %a = trunc." + name + " %x %b = trunc." + name + " %y\n";
    const std::string wide = t == ir::type::i64 ? std::string("%w = or.i64 %r, 0") : std::string("%w = zext.i64 %r");
    const std::string at = std::to_string(size) + ", "; // with an offset, as every other one has
    std::string text =
        std::string("profile kernel.1") + (with_long ? " + atomic_long" : "") + "\nregion @m\nregion @out\n";
    auto add = [&](const std::string &function, const std::string &body) {
      text += "func host @" + function + "(%p: ptr, %x: i64, %y: i64, %to: ptr) {\n^e:" + cut + body +
              "\nstore.i64 @out, %w, %to store.i64 @out, %f, %to + 8 ret }\n";
    };
    for (std::size_t o = 0; o < orders.size(); ++o) {
      const std::string order = orders.at(o);
      for (const std::string &each : changes) {
        const std::string what = "atomic_rmw." + each + "." + name + " @m, %a, %p + " + at + order;
        add(each + "_" + order, "%r = " + what + " " + wide + " %f = or.i64 0, 0");
        add(each + "_only_" + order, "%r = " + what + " %w = or.i64 0, 0 %f = or.i64 0, 0");
      }
      const std::string exchange = "atomic_cmpxchg." + name + " @m, %a, %b, %p + " + at + order;
      add("both_" + order, "%r, %d = " + exchange + " " + wide + " %f = zext.i64 %d");
      add("old_" + order, "%r, %d = " + exchange + " " + wide + " %f = or.i64 0, 0");
      add("done_" + order, "%r, %d = " + exchange + " %w = select.i64 %d, 7, 9 %f = or.i64 0, 0");
      if (o != 2U && o != 3U) {
        add("load_" + order, "%r = atomic_load." + name + " @m, %p + " + at + order + " " + wide + " %f = or.i64 0, 0");
      }
      if (o != 1U && o != 3U) {
        add("store_" + order,
            "atomic_store." + name + " @m, %a, %p + " + at + order + " %w = or.i64 0, 0 %f = or.i64 0, 0");
      }
    }
    const compiled<Target> c(text, options);
    auto check = [&](const std::string &function, std::uint64_t old, std::uint64_t a, std::uint64_t b,
                     std::uint64_t after, const two_words &gives) {
      // Everywhere in a word.
      for (std::size_t offset = 0; offset + size <= 8U; offset += size) {
        atomic_memory is;
        atomic_memory wanted;
        is.put(offset + size, size, old);
        wanted.put(offset + size, size, after);
        two_words r{99, 99};
        const auto pointer = reloco::span<unsigned char>(is.bytes).subspan(offset);
        c.template function<change>(function)(pointer.data(), a, b, &r);
        EXPECT_TRUE(is == wanted) << function << "." << name << " " << old << ", " << a << ", " << b;
        EXPECT_TRUE(r.first == gives.first && r.second == gives.second)
            << function << "." << name << " " << old << ", " << a << ", " << b << ": " << r.first << ", " << r.second;
      }
    };
    const std::vector<std::uint64_t> edges = edges_of(t);
    for (const std::string &order : orders) {
      for (const std::uint64_t old : edges) {
        for (const std::uint64_t a : edges) {
          for (std::size_t k = 0; k < changes.size(); ++k) {
            const std::uint64_t after = changes.at(k) == "xchg" ? a : ir::eval(does.at(k), t, old, a);
            check(changes.at(k) + "_" + order, old, a, 0, after, {old, 0});
            check(changes.at(k) + "_only_" + order, old, a, 0, after, {0, 0});
          }
          for (const std::uint64_t b : {edges.at(1), edges.at(3)}) {
            const std::uint64_t after = old == a ? b : old;
            check("both_" + order, old, a, b, after, {old, old == a ? 1U : 0U});
            check("old_" + order, old, a, b, after, {old, 0});
            check("done_" + order, old, a, b, after, {old == a ? 7U : 9U, 0});
          }
          if (order != "acquire" && order != "acq_rel") {
            check("store_" + order, old, a, 0, a, {0, 0});
          }
        }
        if (order != "release" && order != "acq_rel") {
          check("load_" + order, old, 0, 0, old, {old, 0});
        }
      }
    }
  }
}

/// More values than there are registers, while atomic accesses need some of their own. Without @p exchanges, other
/// operations do the same as those, so that only the others ask for registers.
template <class Target>
void check_atomics_among_many_values(bool exchanges, const typename Target::options &options = {}) {
  constexpr unsigned count = 30;
  std::string text = "profile kernel.1\nregion @m\nfunc host @f(%p: ptr) -> i32 {\n^e:\n";
  for (unsigned i = 0; i < count; ++i) {
    text += "%v" + std::to_string(i) + " = load.i32 @m, %p + " + std::to_string(16U + 4U * i) + "\n";
  }
  text += "%a = atomic_rmw.add.i32 @m, %v3, %p, seq_cst\n%b = atomic_rmw.smax.i8 @m, %x, %p + 5, seq_cst\n";
  if (exchanges) {
    text += "%c, %d = atomic_cmpxchg.i32 @m, %v4, %v5, %p + 8, seq_cst\n"
            "%g, %h = atomic_cmpxchg.i16 @m, %y, 77, %p + 14, seq_cst\n";
  } else {
    text += "%c = load.i32 @m, %p + 8\nstore.i32 @m, %v5, %p + 8\n%d = icmp.eq.i32 %c, %v4\n"
            "%g = load.i16 @m, %p + 14\nstore.i16 @m, 77, %p + 14\n%h = icmp.eq.i16 %g, %y\n";
  }
  text.insert(text.find("%a = "), "%x = trunc.i8 %v6\n%y = trunc.i16 %v7\n");
  text += "%b2 = zext.i32 %b\n%d2 = zext.i32 %d\n%g2 = zext.i32 %g\n%h2 = zext.i32 %h\n%s = or.i32 %a, 0\n";
  std::string sum = "%s";
  const std::vector<std::string> others{"%b2", "%c", "%d2", "%g2", "%h2"};
  std::vector<std::string> all = others;
  for (unsigned i = 0; i < count; ++i) {
    all.push_back("%v" + std::to_string(i));
  }
  for (std::size_t i = 0; i < all.size(); ++i) {
    const std::string scaled = "%m" + std::to_string(i);
    const std::string next = "%s" + std::to_string(i);
    text += scaled + " = mul.i32 " + sum + ", 31\n" + next + " = add.i32 " + scaled + ", " + all.at(i) + "\n";
    sum = next;
  }
  text += "ret " + sum + "\n}";
  const compiled<Target> c(text, options);
  std::vector<std::uint32_t> words(4U + count);
  for (std::uint32_t i = 0; i < words.size(); ++i) {
    words.at(i) = 0x01010101U * (i + 100U);
  }
  words.at(2) = words.at(8);         // so that this is exchanged
  words.at(3) = words.at(11) << 16U; // and this, in the upper half
  std::uint32_t expected = words.at(0);
  const std::vector<std::uint32_t> old{words.at(1) >> 8U & 0xFFU, words.at(2), 1U, words.at(3) >> 16U, 1U};
  for (const std::uint32_t each : old) {
    expected = expected * 31U + each;
  }
  for (std::size_t i = 4; i < words.size(); ++i) {
    expected = expected * 31U + words.at(i);
  }
  std::vector<std::uint32_t> after = words;
  after.at(0) += words.at(7);
  after.at(1) = (words.at(1) & 0xFFFF00FFU) | (words.at(10) & 0xFFU) << 8U;
  after.at(2) = words.at(9);
  after.at(3) = 77U << 16U;
  EXPECT_EQ(c.template function<std::uint32_t(void *)>("f")(words.data()), expected);
  EXPECT_EQ(words, after);
}

/// Threads that change the same words, and parts of one word, and other memory while they have a lock.
template <class Target>
void check_atomics_between_threads(std::uint32_t rounds, const typename Target::options &options = {}) {
  constexpr std::uint32_t most = 4;
  const compiled<Target> c(R"(profile kernel.1
region @m
func host @run(%p: ptr, %n: i32) {
^e:
  br ^loop(%n)
^loop(%left: i32):
  %1 = atomic_rmw.add.i32 @m, 1, %p, relaxed
  %2 = atomic_rmw.add.i8 @m, 1, %p + 4, relaxed
  %3 = atomic_rmw.add.i8 @m, 3, %p + 5, relaxed
  %4 = atomic_rmw.xor.i16 @m, 0x5A5A, %p + 6, acq_rel
  %first = atomic_load.i32 @m, %p + 8, relaxed
  br ^try(%first)
^try(%old: i32):
  %new = add.i32 %old, 5
  %now, %done = atomic_cmpxchg.i32 @m, %old, %new, %p + 8, relaxed
  br_if %done, ^lock, ^try(%now)
^lock:
  %taken = atomic_rmw.xchg.i8 @m, 1, %p + 12, acquire
  %free = icmp.eq.i8 %taken, 0
  br_if %free, ^mine, ^lock
^mine:
  %a = load.i32 @m, %p + 16
  %b = load.i32 @m, %p + 20
  %a2 = add.i32 %a, 1
  %b2 = add.i32 %b, %a2
  store.i32 @m, %a2, %p + 16
  store.i32 @m, %b2, %p + 20
  atomic_store.i8 @m, 0, %p + 12, release
  %fewer = sub.i32 %left, 1
  %more = icmp.ne.i32 %fewer, 0
  br_if %more, ^loop(%fewer), ^out
^out:
  ret
})",
                           options);
  reloco::array<std::atomic<std::uint32_t>, 8> words{};
  const auto run = c.template function<void(void *, std::uint32_t)>("run");
  std::atomic<std::uint32_t> waiting{0};
  const auto done = reloco::scope([&](reloco::thread_scope &threads) {
    std::vector<reloco::result<reloco::scoped_join_handle<void>>> running; // each waits for its thread when it goes
    for (std::uint32_t i = 0; i < most; ++i) {
      running.push_back(threads.spawn([&] {
        waiting.fetch_add(1);
        while (waiting.load() < most) { // all at once
          std::this_thread::yield();
        }
        run(words.data(), rounds);
      }));
    }
    for (const auto &each : running) {
      ASSERT_TRUE(each.has_value());
    }
  });
  EXPECT_TRUE(done.has_value());
  const std::uint32_t all = most * rounds;
  EXPECT_EQ(words[0].load(), all);
  EXPECT_EQ(words[1].load(), (all & 0xFFU) | (all * 3U & 0xFFU) << 8U); // an even number of the same `xor`s
  EXPECT_EQ(words[2].load(), all * 5U);
  EXPECT_EQ(words[3].load(), 0U);
  EXPECT_EQ(words[4].load(), all);
  EXPECT_EQ(words[5].load(), static_cast<std::uint32_t>(std::uint64_t{all} * (std::uint64_t{all} + 1U) / 2U));
}

/// Runs random programs, as they are and optimized; `options_for(seed)` are the options for one.
template <class Target, class OptionsFor> void check_random_programs(std::uint32_t most, OptionsFor options_for) {
  const seeds chosen = seeds_to_test(most);
  for (std::uint32_t i = 0; i < chosen.count; ++i) {
    const std::uint32_t seed = chosen.first + i;
    const std::string text = program_for(seed, true);
    const ir::module m = parsed(text);
    ir::module better = parsed(text);
    ASSERT_TRUE(ir::try_optimize(better, reloco::default_allocator()).has_value());
    const typename Target::options options = options_for(seed);
    const compiled<Target> plain(parsed(text), options);
    const compiled<Target> optimized(std::move(better), options);
    ASSERT_FALSE(::testing::Test::HasFailure()) << "seed " << seed;
    random_inputs inputs(seed);
    for (int round = 0; round < 6; ++round) {
      inputs.next();
      const state expected = interpreted(m, inputs.numbers(), inputs.bytes());
      EXPECT_EQ(plain.native(inputs.numbers(), inputs.bytes()), expected);
      EXPECT_EQ(optimized.native(inputs.numbers(), inputs.bytes()), expected) << "optimized";
      ASSERT_FALSE(::testing::Test::HasFailure()) << "seed " << seed << ", round " << round << "\n" << text;
    }
  }
}

#endif

} // namespace microjit_test
