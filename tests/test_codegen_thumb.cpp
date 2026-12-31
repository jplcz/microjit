// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "program_runner.hpp"
#include "random_program.hpp"

#include "codegen_checks.hpp"

#include <microjit/codegen/placement.hpp>
#include <microjit/codegen/thumb.hpp>
#include <microjit/ir/optimizer.hpp>
#include <microjit/ir/text.hpp>
#if defined(__arm__) && defined(__linux__)
#include <microjit/os/linux.hpp>
#endif

#include <reloco/default_allocator.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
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
const char *RELOCO_STATIC_STR refusal(reloco::string_view text, const thumb_options &options = {}) {
  const ir::module m = parsed(text);
  const auto code = try_compile_thumb(m, reloco::default_allocator(), options);
  return code ? "" : code.error().message;
}

/// The code of one function, as halfwords.
std::vector<unsigned> halfwords(reloco::string_view text) {
  const ir::module m = parsed(text);
  const auto code = try_compile_thumb(m, reloco::default_allocator());
  EXPECT_TRUE(code.has_value()) << code.error().message;
  std::vector<unsigned> all;
  for (std::size_t i = 0; i + 1U < code.value().bytes.size(); i += 2U) {
    all.push_back(code.value().bytes[i] | unsigned{code.value().bytes[i + 1U]} << 8U);
  }
  return all;
}

struct thumb {
  using options = thumb_options;
  static reloco::expected<machine_code, ir::problem> compile(const ir::module &m, const options &o) {
    return try_compile_thumb(m, reloco::default_allocator(), o);
  }
};

class CodegenThumb : public ::testing::Test {};

// Generating is possible on every host.
TEST_F(CodegenThumb, RefusesWhatItCannotDo) {
  EXPECT_STREQ(refusal("profile kernel.1 func @f() -> (i64, i64, i32) { ^e: ret 1, 2, 3 }"),
               "the function has more results than there are registers for them");
  EXPECT_STREQ(refusal("profile kernel.1 func @f(%a: i32) -> i32 { ^e: tail_call @g(%a, 1, 2) }\n"
                       "func @g(%a: i32, %b: i64, %c: i64) -> i32 { ^e: ret 0 }"),
               "the tail call passes more arguments on the stack than its function was given");
  thumb_options tight;
  tight.most_frame = 16;
  EXPECT_STREQ(refusal("profile kernel.1 external @g(i64, i64, i64, i64, i64)\n"
                       "func @f() { ^e: call @g(1, 2, 3, 4, 5) ret }",
                       tight),
               "the function needs more stack than allowed");
}

// Host functions return any number of results, in memory.
TEST_F(CodegenThumb, HostFunctionsMayHaveManyResults) {
  EXPECT_STREQ(refusal("profile kernel.1 func host @f() -> (i64, i64, i32) { ^e: ret 1, 2, 3 }"), "");
}

// `dmb` before what releases, and after what acquires.
TEST_F(CodegenThumb, OrderOfMemory) {
  const auto order = [](const std::string &operation) {
    const std::vector<std::uint16_t> found =
        microjit_test::order_of_memory<thumb, std::uint16_t>(operation, [](std::uint16_t i) {
          return i == 0xF3BFU || (i & 0xFFE0U) == 0xE840U || (i & 0xFF80U) == 0xF880U;
        });
    std::string text;
    for (const std::uint16_t each : found) {
      text.push_back(each == 0xF3BFU               ? 'b'
                     : (each & 0xFFF0U) == 0xE850U ? 'l'
                     : (each & 0xFFF0U) == 0xE840U ? 's'
                                                   : 'a');
    }
    return text;
  };
  EXPECT_EQ(order("%x = atomic_load.i32 @m, %p + 2048, relaxed"), "a");
  EXPECT_EQ(order("%x = atomic_load.i32 @m, %p + 2048, acquire"), "ab");
  EXPECT_EQ(order("%x = atomic_load.i32 @m, %p + 2048, seq_cst"), "ab");
  EXPECT_EQ(order("atomic_store.i32 @m, %a, %p + 2048, relaxed"), "a");
  EXPECT_EQ(order("atomic_store.i32 @m, %a, %p + 2048, release"), "ba");
  EXPECT_EQ(order("atomic_store.i32 @m, %a, %p + 2048, seq_cst"), "bab");
  const std::string change = "%x = atomic_rmw.add.i32 @m, %a, %p, ";
  const std::string exchange = "%x, %d = atomic_cmpxchg.i32 @m, %a, %b, %p, ";
  for (const std::string &each : {change, exchange}) {
    EXPECT_EQ(order(each + "relaxed"), "ls");
    EXPECT_EQ(order(each + "acquire"), "lsb");
    EXPECT_EQ(order(each + "release"), "bls");
    EXPECT_EQ(order(each + "acq_rel"), "blsb");
    EXPECT_EQ(order(each + "seq_cst"), "blsb");
  }
  EXPECT_EQ(order("fence release"), "b");
}

// The carry between the halves stays in the flags: push {lr}; sub sp; adds; adc; ...
TEST_F(CodegenThumb, LongSumsKeepTheCarryInTheFlags) {
  const std::vector<unsigned> code =
      halfwords("profile kernel.1 func @f(%a: i64, %b: i64) -> i64 { ^e: %c = add.i64 %a, %b ret %c }");
  std::size_t selects = 0;
  for (const unsigned each : code) {
    selects += (each & 0xFF00U) == 0xBF00U && (each & 0xFU) != 0U ? 1U : 0U; // `it`, as if the carry became a number
  }
  EXPECT_EQ(selects, 0U);
}

// The CPU loads the address of an external as a whole word, wherever it is.
TEST_F(CodegenThumb, AddressesOfExternalsAreAligned) {
  // A call takes 14 bytes here, so one more moves the addresses by half a word.
  for (const std::size_t calls : {std::size_t{1}, std::size_t{2}, std::size_t{3}, std::size_t{4}, std::size_t{1200}}) {
    std::string text = "profile kernel.1\nexternal @g(i32)\nfunc @f() { ^e:\n";
    for (std::size_t i = 0; i < calls; ++i) {
      text += "call @g(70000)\n";
    }
    text += "ret }";
    const ir::module m = parsed(text);
    const auto code = try_compile_thumb(m, reloco::default_allocator());
    ASSERT_TRUE(code.has_value());
    EXPECT_EQ(code.value().addresses.size(), calls);
    for (const address_slot &each : code.value().addresses) {
      EXPECT_EQ(each.at % 4U, 0U) << calls;
    }
  }
}

#if defined(__arm__) && defined(__linux__)

/// How far the stack pointer is from a multiple of 8, with garbage above the 16 bits that generated code expects.
std::uint32_t misaligned() {
  std::uint32_t sp = 0;
  RELOCO_UNSAFE("only reads the stack pointer") { __asm__("mov %0, sp" : "=r"(sp)); }
  return sp % 8U | 0xABCD0000U;
}

using backend = microjit::os::linux_backend_tag;
using microjit_test::address;
using microjit_test::look;
using microjit_test::many;
using microjit_test::memory;
using microjit_test::mix;
using microjit_test::peek;
using microjit_test::state;
using microjit_test::touch;
using microjit_test::two_words;

/// A module, and its code in executable memory.
class compiled {
public:
  explicit compiled(reloco::string_view text) : compiled(parsed(text)) {}
  explicit compiled(ir::module m) : m_(std::move(m)) {
    context_ = microjit::os::os_backend_traits<backend>::try_create_context().value();
    const auto code = try_compile_thumb(m_, reloco::default_allocator());
    EXPECT_TRUE(code.has_value()) << code.error().message;
    std::vector<std::uintptr_t> externals(m_.symbols().size());
    set(externals, "mix", address(mix));
    set(externals, "many", address(many));
    set(externals, "touch", address(touch));
    set(externals, "look", address(look));
    set(externals, "peek", address(peek));
    set(externals, "misaligned", address(misaligned));
    placed_.emplace_back(placed_code<backend>::try_place(context_, code.value(), externals).value());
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
};

TEST_F(CodegenThumb, Loop) {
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

/// Calls a function of two numbers of type @p t. Whatever is above a small one is garbage.
std::uint64_t call(const compiled &c, const std::string &name, ir::type t, std::uint64_t a, std::uint64_t b) {
  if (t == ir::type::i64) {
    return c.function<std::uint64_t(std::uint64_t, std::uint64_t)>(name)(a, b);
  }
  const unsigned bits = ir::integer_bits(t);
  const std::uint32_t garbage = bits == 32U ? 0U : 0xA5A5A5A5U << bits;
  return c.function<std::uint64_t(std::uint32_t, std::uint32_t)>(name)(static_cast<std::uint32_t>(a) | garbage,
                                                                       static_cast<std::uint32_t>(b) | garbage);
}

// Every operation in every size with values at the edges, against `eval`; the second operand is also a constant.
TEST_F(CodegenThumb, IntegersAtTheEdges) {
  const std::vector<std::string> binary{"add",  "sub",  "mul",  "umulh", "smulh", "udiv", "sdiv",
                                        "urem", "srem", "and",  "or",    "xor",   "shl",  "lshr",
                                        "ashr", "rotl", "rotr", "umin",  "umax",  "smin", "smax"};
  const std::vector<std::string> unary{"neg", "not", "clz", "ctz", "popcnt", "bswap"};
  for (const ir::type t : {ir::type::i1, ir::type::i8, ir::type::i16, ir::type::i32, ir::type::i64}) {
    const unsigned bits = ir::integer_bits(t);
    const std::uint64_t mask = ~std::uint64_t{0} >> (64U - bits);
    std::vector<std::uint64_t> edges;
    for (const std::uint64_t each : {std::uint64_t{0}, std::uint64_t{1}, std::uint64_t{2}, std::uint64_t{7}, mask,
                                     mask - 1U, mask >> 1U, (mask >> 1U) + 1U, std::uint64_t{0x123456789ABCDEFU}}) {
      edges.push_back(each & mask);
    }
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
    const compiled c(text);
    for (std::size_t x = 0; x < edges.size(); ++x) {
      const std::uint64_t a = edges.at(x);
      for (std::size_t y = 0; y < edges.size(); ++y) {
        const std::uint64_t b = edges.at(y);
        for (std::size_t i = 0; i < binary.size(); ++i) {
          const std::string &op = binary.at(i);
          const std::uint64_t expected = ir::eval(static_cast<ir::int_op>(i), t, a, b);
          EXPECT_EQ(call(c, op, t, a, b), expected) << op << "." << name << " " << a << ", " << b;
          EXPECT_EQ(call(c, op + "_r" + std::to_string(y), t, a, 0), expected)
              << op << "." << name << " " << a << ", constant " << b;
          EXPECT_EQ(call(c, op + "_l" + std::to_string(x), t, 0, b), expected)
              << op << "." << name << " constant " << a << ", " << b;
        }
      }
      for (std::size_t i = 0; i < unary.size(); ++i) {
        if (unary.at(i) != "bswap" || bits >= 16U) {
          EXPECT_EQ(call(c, unary.at(i), t, a, 0), ir::eval(static_cast<ir::int_unary_op>(i), t, a))
              << unary.at(i) << "." << name << " " << a;
        }
      }
    }
  }
}

// 40 values go around in a loop: far more than there are registers, and more than are moved directly.
TEST_F(CodegenThumb, ManyBlockParameters) {
  std::string text = "profile kernel.1\nfunc host @f(%n: i32) -> i32 {\n^e: br ^loop(%n";
  std::string parameters;
  std::string turned;
  std::string fixed;
  for (int i = 0; i < 40; ++i) {
    const std::string s = std::to_string(i);
    const std::string n = std::to_string(i + 1);
    text += ", " + std::to_string(i * i);
    parameters += ", %x" + s + ": i32";
    turned += ", %x" + std::to_string((i + 1) % 40);
    fixed += " %m" + n + " = mul.i32 %t" + s + ", 3 %t" + n + " = add.i32 %m" + n + ", %x" + s;
  }
  text += ")\n^loop(%i: i32" + parameters +
          "): %less = sub.i32 %i, 1 %more = icmp.ne.i32 %less, 0\n br_if %more, ^loop(%less" + turned +
          "), ^done\n^done: %t0 = add.i32 0, 0" + fixed + " ret %t40 }";
  const compiled c(text);
  for (const unsigned n : {1U, 2U, 39U, 100U}) {
    std::uint32_t expected = 0;
    for (unsigned i = 0; i < 40U; ++i) {
      const std::uint32_t x = (i + n - 1U) % 40U;
      expected = expected * 3U + x * x;
    }
    EXPECT_EQ(c.function<std::uint32_t(std::uint32_t)>("f")(n), expected);
  }
}

struct mixed {
  std::uint32_t a;
  std::uint64_t b;
  std::uint32_t c;
};

// An i64 starts at an even register, or at a multiple of 8 on the stack; other arguments do not go back into the gap.
TEST_F(CodegenThumb, CallingConventionOfCpp) {
  const compiled c(R"(profile kernel.1
func host @f(%a: i32, %b: i64, %c: i32, %d: i64, %e: i16) -> i64 {
^entry:
  %a2 = zext.i64 %a
  %c2 = zext.i64 %c
  %e2 = zext.i64 %e
  %1 = mul.i64 %a2, 10000
  %2 = mul.i64 %b, 1000
  %3 = mul.i64 %c2, 100
  %4 = mul.i64 %d, 10
  %5 = add.i64 %1, %2
  %6 = add.i64 %5, %3
  %7 = add.i64 %6, %4
  %8 = add.i64 %7, %e2
  ret %8
}
func @inner(%a: i32, %b: i64) -> (i32, i64, i32) {
^entry:
  %c = add.i32 %a, 1
  ret %a, %b, %c
}
func host @g(%a: i32, %b: i64) -> (i32, i64, i32) {
^entry:
  %c, %d, %e = call @inner(%a, %b)
  ret %c, %d, %e
})");
  const auto f =
      c.function<std::uint64_t(std::uint32_t, std::uint64_t, std::uint32_t, std::uint64_t, std::uint32_t)>("f");
  EXPECT_EQ(f(1, 2, 3, 4, 0xABCD0005U), 12345U);
  const mixed r = c.function<mixed(std::uint32_t, std::uint64_t)>("g")(7, 0x123456789ABCDEFU);
  EXPECT_EQ(r.a, 7U);
  EXPECT_EQ(r.b, 0x123456789ABCDEFU);
  EXPECT_EQ(r.c, 8U);
}

// With each number of registers to save and of words in the frame.
TEST_F(CodegenThumb, CallsKeepTheStackAlignedAndCutResults) {
  for (int kept = 0; kept < 16; ++kept) {
    std::string text = "profile kernel.1\nexternal @misaligned() -> i16\nfunc host @f(%a: i32) -> i32 {\n^e:\n";
    std::string sums = "%s0 = zext.i32 %r\n";
    for (int i = 0; i < kept; ++i) {
      const std::string n = std::to_string(i);
      text += "%x" + n + " = mul.i32 %a, " + std::to_string(i + 3) + "\n";
      sums += "%s" + std::to_string(i + 1) + " = add.i32 %s" + n + ", %x" + n + "\n";
    }
    text += "%r = call @misaligned()\n" + sums + "ret %s" + std::to_string(kept) + " }";
    const compiled c(text);
    EXPECT_EQ(c.function<std::uint32_t(std::uint32_t)>("f")(0), 0U) << kept;
  }
}

TEST_F(CodegenThumb, Switches) { microjit_test::check_switches<thumb>(); }
TEST_F(CodegenThumb, Dispatch) { microjit_test::check_dispatch<thumb>(); }
TEST_F(CodegenThumb, IndirectCalls) { microjit_test::check_indirect_calls<thumb>(); }
TEST_F(CodegenThumb, IndirectExternals) { microjit_test::check_indirect_externals<thumb>(); }
TEST_F(CodegenThumb, ThreadedCode) { microjit_test::check_threaded_code<thumb>(); }
TEST_F(CodegenThumb, Links) { microjit_test::check_links<thumb>(); }
TEST_F(CodegenThumb, Variables) { microjit_test::check_variables<thumb>(200); }
TEST_F(CodegenThumb, Atomics) { microjit_test::check_atomics<thumb>({}, false); }
TEST_F(CodegenThumb, AtomicsAmongManyValues) {
  microjit_test::check_atomics_among_many_values<thumb>(true);
  microjit_test::check_atomics_among_many_values<thumb>(false);
}
TEST_F(CodegenThumb, AtomicsBetweenThreads) { microjit_test::check_atomics_between_threads<thumb>(50000); }
TEST_F(CodegenThumb, LinkWhileRunning) { microjit_test::check_link_while_running<thumb>(); }
TEST_F(CodegenThumb, ResultsInMemory) { microjit_test::check_results_in_memory<thumb>(); }
TEST_F(CodegenThumb, StackSlots) {
  thumb::options options;
  options.most_frame = 4096;
  microjit_test::check_stack_slots<thumb>(1000, 8, options);
  EXPECT_STREQ(microjit_test::refusal<thumb>(
                   "profile kernel.1 func @f() -> ptr { ^e: %s = stack_slot 0x100000, align 1 ret %s }"),
               "the function needs more stack than allowed");
  EXPECT_STREQ(
      microjit_test::refusal<thumb>("profile kernel.1 func @f() -> ptr { ^e: %s = stack_slot 4, align 16 ret %s }"),
      "a stack slot needs a greater alignment than the stack has");
}
TEST_F(CodegenThumb, DispatchInMemory) { microjit_test::check_dispatch_in_memory<thumb>(); }

// So many calls that the addresses of the externals cannot all be after the function.
TEST_F(CodegenThumb, LongFunction) {
  std::string text = "profile kernel.1\nexternal @mix(i32, i64) -> i64\nfunc host @f(%x0: i64) -> i64 {\n^e:\n";
  std::uint64_t expected = 5;
  for (std::uint32_t i = 0; i < 1500; ++i) {
    const std::string next = std::to_string(i + 1U);
    text += "%x" + next + " = call @mix(" + std::to_string(i) + ", %x" + std::to_string(i) + ")\n";
    expected = mix(i, expected);
  }
  text += "ret %x1500 }";
  const compiled c(text);
  EXPECT_EQ(c.function<std::uint64_t(std::uint64_t)>("f")(5), expected);
}

// The address of the external has to be in the middle of the sums, some of which have a carry in the flags.
TEST_F(CodegenThumb, LongCodeAfterACall) {
  std::string text = "profile kernel.1\nexternal @mix(i32, i64) -> i64\nfunc host @f(%a: i64) -> i64 {\n^e:\n"
                     "%x0 = call @mix(1, %a)\n";
  std::uint64_t expected = mix(1, 0xFFFFFFFFU);
  for (std::uint64_t i = 0; i < 2000; ++i) {
    const std::string next = std::to_string(i + 1U);
    text +=
        "%x" + next + " = add.i64 %x" + std::to_string(i) + ", " + std::to_string(i * 0x10001U + 0xFFFF0000U) + "\n";
    expected = ir::eval(ir::int_op::add, ir::type::i64, expected, i * 0x10001U + 0xFFFF0000U);
  }
  text += "ret %x2000 }";
  const compiled c(text);
  EXPECT_EQ(c.function<std::uint64_t(std::uint64_t)>("f")(0xFFFFFFFFU), expected);
}

void compare_with_interpreter(std::uint32_t first, std::uint32_t count) {
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::uint32_t seed = first + i;
    const std::string text = microjit_test::program_for(seed);
    const ir::module m = parsed(text);
    ir::module better = parsed(text);
    ASSERT_TRUE(ir::try_optimize(better, reloco::default_allocator()).has_value());
    const compiled plain(parsed(text));
    const compiled optimized(std::move(better));
    ASSERT_FALSE(::testing::Test::HasFailure()) << "seed " << seed;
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

TEST_F(CodegenThumb, RandomPrograms) {
  const microjit_test::seeds chosen = microjit_test::seeds_to_test(200);
  compare_with_interpreter(chosen.first, chosen.count);
}

#endif

} // namespace
