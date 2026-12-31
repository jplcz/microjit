// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// A program without any system below it, for a Cortex-M or a RISC-V CPU with 32 bits: it reads IR, compiles it, and
// runs the code from RAM, and compares that with the interpreter. A timer interrupts it all the time, and a Cortex-M is
// told to fault on a division by 0. startup.c has what is needed to run without a system.

#include "../program_externals.hpp"

#include <microjit/codegen/placement.hpp>
#if defined(__riscv)
#include <microjit/codegen/riscv.hpp>
#else
#include <microjit/codegen/thumb.hpp>
#endif
#include <microjit/ir/eval.hpp>
#include <microjit/ir/interpreter.hpp>
#include <microjit/ir/optimizer.hpp>
#include <microjit/ir/text.hpp>
#include <microjit/os/flat_memory.hpp>

#include <reloco/allocator.hpp>
#include <reloco/array.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>
#include <reloco/tlsf_allocator.hpp>
#include <reloco/value_ref.hpp>

#include <cstddef>
#include <cstdint>
#include <utility>

extern "C" {
// In startup.c.
void firmware_print(const char *text) noexcept;
[[noreturn]] void firmware_fail(const char *why, std::uint32_t n) noexcept;
// Where interrupts are counted as those of generated code.
RELOCO_UNSAFE("only its address and size are used") extern unsigned char code_memory[64 * 1024];
}

namespace {

namespace ir = microjit::ir;
using namespace microjit::codegen;
using microjit_test::two_words;

[[noreturn]] void fail(const char *why, std::uint32_t n) noexcept {
  RELOCO_UNSAFE("startup.c defines it like this") { firmware_fail(why, n); }
}

// --- Memory ---

using backend = microjit::os::flat_memory_tag<64, 1024>;
using traits = microjit::os::os_backend_traits<backend>;

RELOCO_UNSAFE("only its address and size are used") alignas(16) std::byte heap_memory[3U << 20U];

// --- The CPU ---

#if defined(__riscv)
/// With @p all that a CPU can have, or with what every CPU has.
auto compile(const ir::module &m, bool all, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
  riscv_options options;
  options.zba = all;
  options.zbb = all;
  options.zicond = all;
  return try_compile_riscv32(m, alloc, options);
}
#else
auto compile(const ir::module &m, bool, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
  return try_compile_thumb(m, alloc);
}
#endif

// --- The tests ---

struct program {
  std::uint32_t seed;
  const char *text;
};
#include "programs.inc"

template <class T> std::uintptr_t address(T *p) noexcept { return reinterpret_cast<std::uintptr_t>(p); }

using numbers = reloco::array<std::uint64_t, 7>;
struct state {
  two_words results{};
  alignas(8) reloco::array<unsigned char, 352> bytes{}; // for atomic accesses
};

class random_numbers {
public:
  std::uint64_t next() noexcept {
    state_ ^= state_ << 13U;
    state_ ^= state_ >> 7U;
    state_ ^= state_ << 17U;
    return state_;
  }

private:
  std::uint64_t state_ = 88172645463325252U;
};

void interpret(const ir::module &m, const numbers &a, state &s, reloco::allocator_ref alloc) noexcept {
  unsigned char *const memory = s.bytes.data();
  const reloco::array<std::uint64_t, 8> arguments{{address(memory), a[0], a[1], a[2], a[3], a[4], a[5], a[6]}};
  reloco::array<std::uint64_t, 2> results{};
  auto engine = [&](ir::symbol callee, reloco::span<const std::uint64_t> given,
                    reloco::span<std::uint64_t> gives) noexcept {
    const auto u32 = [&](std::size_t i) { return static_cast<std::uint32_t>(given[i]); };
    if (callee == m.find("mix").value()) {
      gives[0] = microjit_test::mix(u32(0), given[1]);
    } else if (callee == m.find("many").value()) {
      const two_words r = microjit_test::many(given[0], u32(1), static_cast<std::uint16_t>(given[2]),
                                              static_cast<std::uint8_t>(given[3]), given[4] != 0U, given[5], given[6],
                                              u32(7), given[8]);
      gives[0] = r.first;
      gives[1] = r.second;
    } else if (callee == m.find("look").value()) {
      gives[0] = microjit_test::look(memory);
    } else {
      gives[0] = microjit_test::touch(memory, u32(1)) ? 1U : 0U;
    }
  };
  ir::interpreter run(m, engine, alloc);
  const auto end = run.try_call(m.find("f").value(), arguments, results, 10000000);
  if (!end || end.value() != ir::outcome::returned) {
    fail("the interpreter did not finish", 0);
  }
  s.results = two_words{results[0], results[1]};
}

/// Reads a literal; @p n is what to print if that fails.
ir::module read(const char *literal, std::uint32_t n, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
  reloco::string_view text;
  RELOCO_UNSAFE("a literal") { text = reloco::string_view(literal, __builtin_strlen(literal)); }
  auto m = ir::parse(text, alloc);
  if (!m) {
    fail("cannot parse", n);
  }
  return std::move(m).value();
}

struct external {
  reloco::string_view name;
  std::uintptr_t address = 0;
};

/// Generates code for @p m and puts it into memory; @p n is what to print if that fails.
placed_code<backend> place(const traits::context_type &context RELOCO_LIFETIMEBOUND, const ir::module &m, bool all,
                           reloco::span<const external> externals, std::uint32_t n,
                           reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept {
  const auto code = compile(m, all, alloc);
  if (!code) {
    fail(code.error().message, n);
  }
  reloco::vector<std::uintptr_t> addresses(alloc);
  if (!addresses.try_resize(m.symbols().size(), std::uintptr_t{0})) {
    fail("out of memory", n);
  }
  for (const external &each : externals) {
    addresses[m.find(each.name).value().index] = each.address;
  }
  auto placed = placed_code<backend>::try_place(context, code.value(), addresses);
  if (!placed) {
    fail("cannot place", n);
  }
  return std::move(placed).value();
}

void check(const program &p, const traits::context_type &context, bool optimize, random_numbers &random,
           reloco::allocator_ref alloc) noexcept {
  ir::module m = read(p.text, p.seed, alloc);
  if (optimize && !ir::try_optimize(m, alloc)) {
    fail("cannot optimize", p.seed);
  }
  const reloco::array<external, 4> externals{{{"mix", address(microjit_test::mix)},
                                              {"many", address(microjit_test::many)},
                                              {"touch", address(microjit_test::touch)},
                                              {"look", address(microjit_test::look)}}};
  const placed_code<backend> placed = place(context, m, optimize, externals, p.seed, alloc);
  using function = two_words (*)(unsigned char *, std::uint64_t, std::uint64_t, std::uint32_t, std::uint16_t,
                                 std::uint8_t, bool, std::uint64_t);
  const auto f = reinterpret_cast<function>(placed.address(m.find("f").value()));
  for (int round = 0; round < 6; ++round) {
    numbers a{};
    for (std::uint64_t &each : a) {
      const std::uint64_t any = random.next();
      const std::uint64_t kind = random.next() % 4U;
      each = kind == 0U ? any % 3U : kind == 1U ? ~(any % 3U) : any;
    }
    a[2] = static_cast<std::uint32_t>(a[2]);
    a[3] = static_cast<std::uint16_t>(a[3]);
    a[4] = static_cast<std::uint8_t>(a[4]);
    a[5] %= 2U;
    // Both use the same memory, one after the other, because programs can see its address.
    state start;
    for (unsigned char &each : start.bytes) {
      each = static_cast<unsigned char>(random.next());
    }
    state now = start;
    interpret(m, a, now, alloc);
    const state expected = now;
    now = start;
    now.results = f(now.bytes.data(), a[0], a[1], static_cast<std::uint32_t>(a[2]), static_cast<std::uint16_t>(a[3]),
                    static_cast<std::uint8_t>(a[4]), a[5] != 0U, a[6]);
    if (now.results.first != expected.results.first || now.results.second != expected.results.second ||
        !(now.bytes == expected.bytes)) {
      fail(optimize ? "wrong result of the optimized program" : "wrong result of the program", p.seed);
    }
  }
}

/// Calls every function of `edges`, in the order in which make_programs.cpp writes them, with numbers at which
/// operations do something special.
void check_edges(const traits::context_type &context, bool all, reloco::allocator_ref alloc) noexcept {
  const ir::module m = read(edges, 0, alloc);
  const placed_code<backend> placed = place(context, m, all, {}, 0, alloc);
  const auto compare = [&](std::uint32_t which, std::uint64_t a, std::uint64_t b, bool c, std::uint64_t value,
                           bool flag) noexcept {
    using function = two_words (*)(std::uint64_t, std::uint64_t, bool);
    const auto f = reinterpret_cast<function>(placed.address(ir::symbol{which}));
    const two_words r = f(a, b, c);
    if (r.first != value || r.second != (flag ? 1U : 0U)) {
      fail("wrong result at the edges, of the function", which);
    }
  };
  std::uint32_t next = 0;
  for (const ir::type t : {ir::type::i1, ir::type::i8, ir::type::i16, ir::type::i32, ir::type::i64}) {
    const std::uint64_t mask = ~std::uint64_t{0} >> (64U - ir::integer_bits(t));
    const std::uint32_t first = next;
    const reloco::array<std::uint64_t, 9> numbers_at_edges{
        {0, 1, 2, 7, mask, mask - 1U, mask >> 1U, (mask >> 1U) + 1U, 0x123456789ABCDEFU}};
    for (const std::uint64_t x : numbers_at_edges) {
      for (const std::uint64_t y : numbers_at_edges) {
        const std::uint64_t a = x & mask;
        const std::uint64_t b = y & mask;
        next = first;
        for (std::uint32_t op = 0; op <= static_cast<std::uint32_t>(ir::int_op::smax); ++op) {
          compare(next++, a, b, false, ir::eval(static_cast<ir::int_op>(op), t, a, b), false);
        }
        const std::uint32_t last = static_cast<std::uint32_t>(ir::int_unary_op::bswap);
        for (std::uint32_t op = 0; op < last + (ir::integer_bits(t) >= 16U ? 1U : 0U); ++op) {
          compare(next++, a, b, false, ir::eval(static_cast<ir::int_unary_op>(op), t, a), false);
        }
        for (std::uint32_t op = 0; op <= static_cast<std::uint32_t>(ir::overflow_op::umul); ++op) {
          const ir::int_with_flag r = ir::eval(static_cast<ir::overflow_op>(op), t, a, b);
          compare(next++, a, b, false, r.value, r.flag);
        }
        const bool carry = (x ^ y) % 2U == 0U;
        const ir::int_with_flag sum = ir::eval_add_carry(t, a, b, carry);
        compare(next++, a, b, carry, sum.value, sum.flag);
        const ir::int_with_flag difference = ir::eval_sub_borrow(t, a, b, carry);
        compare(next++, a, b, carry, difference.value, difference.flag);
        for (std::uint32_t op = 0; op <= static_cast<std::uint32_t>(ir::int_cond::sge); ++op) {
          const bool holds = ir::eval(static_cast<ir::int_cond>(op), t, a, b);
          compare(next++, a, b, false, holds ? a : b, holds);
        }
      }
    }
  }
}

// --- Calls between C++ and generated code, with structs and with pairs of registers ---

struct small {
  std::uint32_t a;
  std::uint32_t b;
};
struct mixed {
  std::uint32_t a;
  std::uint64_t b;
  std::uint32_t c;
};
small make_small(std::uint32_t a, std::uint32_t b) noexcept { return small{a * 3U, b * 5U}; }
mixed make_mixed(std::uint32_t a, std::uint64_t b, std::uint32_t c, std::uint64_t d, std::uint32_t e, std::uint64_t f,
                 std::uint32_t g) noexcept {
  return mixed{a * 3U + c, b * 5U + d,
               e * 7U + g + static_cast<std::uint32_t>(f >> 32U) + static_cast<std::uint32_t>(f)};
}
std::uint64_t split(std::uint32_t a, std::uint64_t b, std::uint64_t c, std::uint64_t d, std::uint64_t e) noexcept {
  return ((a * std::uint64_t{3} + b) * 3U + c) * 3U + (d ^ e >> 7U);
}
/// How far the stack pointer is from where the calling convention wants it.
std::uint32_t misaligned() noexcept {
  std::uint32_t sp = 0;
#if defined(__riscv)
  RELOCO_UNSAFE("only reads the stack pointer") { __asm__("mv %0, sp" : "=r"(sp)); }
  return sp % 16U;
#else
  RELOCO_UNSAFE("only reads the stack pointer") { __asm__("mov %0, sp" : "=r"(sp)); }
  return sp % 8U;
#endif
}

constexpr const char *calls = R"ir(profile kernel.1
external @small(i32, i32) -> (i32, i32)
external @mixed(i32, i64, i32, i64, i32, i64, i32) -> (i32, i64, i32)
external @split(i32, i64, i64, i64, i64) -> i64
external @misaligned() -> i32
func host @pass_small(%a: i32, %b: i32) -> (i32, i32) { ^e: %x, %y = call @small(%b, %a) ret %y, %x }
func host @pass_mixed(%a: i32, %b: i64, %c: i32, %d: i64, %e: i32, %f: i64, %g: i32) -> (i32, i64, i32) {
^e:
  %x, %y, %z = call @mixed(%g, %f, %e, %d, %c, %b, %a)
  ret %z, %y, %x
}
func host @pass_split(%a: i32, %b: i64, %c: i64, %d: i64, %e: i64) -> i64 {
^e:
  %r = call @split(%a, %e, %d, %c, %b)
  ret %r
}
func host @keep_0() -> i32 { ^e: %r = call @misaligned() ret %r }
func host @keep_1(%a: i32) -> i32 { ^e: %r = call @misaligned() %s = add.i32 %r, %a ret %s }
func host @keep_2(%a: i32, %b: i32) -> i32 {
^e:
  %r = call @misaligned()
  %s = add.i32 %r, %a
  %t = add.i32 %s, %b
  ret %t
}
func host @keep_3(%a: i32, %b: i32, %c: i32) -> i32 {
^e:
  %r = call @misaligned()
  %s = add.i32 %r, %a
  %t = add.i32 %s, %b
  %u = add.i32 %t, %c
  ret %u
}
)ir";

void check_calls(const traits::context_type &context, reloco::allocator_ref alloc) noexcept {
  const ir::module m = read(calls, 0, alloc);
  const reloco::array<external, 4> externals{{{"small", address(make_small)},
                                              {"mixed", address(make_mixed)},
                                              {"split", address(split)},
                                              {"misaligned", address(misaligned)}}};
  const placed_code<backend> placed = place(context, m, false, externals, 0, alloc);
  const auto at = [&](reloco::string_view name) noexcept { return placed.address(m.find(name).value()); };
  constexpr std::uint64_t b = 0x123456789ABCDEFU;
  constexpr std::uint64_t d = 0xFEDCBA9876543210U;
  constexpr std::uint64_t f = 0x0F1E2D3C4B5A6978U;
  using number = std::uint32_t;
  using wide = std::uint64_t;

  const small s = reinterpret_cast<small (*)(number, number)>(at("pass_small"))(7, 11);
  const small s_expected = make_small(11, 7);
  if (s.a != s_expected.b || s.b != s_expected.a) {
    fail("wrong struct of two numbers", 0);
  }
  const mixed x = reinterpret_cast<mixed (*)(number, wide, number, wide, number, wide, number)>(at("pass_mixed"))(
      1, b, 2, d, 3, f, 4);
  const mixed x_expected = make_mixed(4, f, 3, d, 2, b, 1);
  if (x.a != x_expected.c || x.b != x_expected.b || x.c != x_expected.a) {
    fail("wrong struct of three numbers", 0);
  }
  const wide r = reinterpret_cast<wide (*)(number, wide, wide, wide, wide)>(at("pass_split"))(5, b, d, f, b + d);
  if (r != split(5, b + d, f, d, b)) {
    fail("wrong arguments in pairs of registers", 0);
  }
  if (reinterpret_cast<number (*)()>(at("keep_0"))() != 0U ||
      reinterpret_cast<number (*)(number)>(at("keep_1"))(1) != 1U ||
      reinterpret_cast<number (*)(number, number)>(at("keep_2"))(1, 2) != 3U ||
      reinterpret_cast<number (*)(number, number, number)>(at("keep_3"))(1, 2, 4) != 7U) {
    fail("the stack is not aligned", 0);
  }
}

// The same calls by name and by address: structs in memory, pairs of registers, and arguments on the stack.
constexpr const char *indirect_calls = R"ir(profile kernel.1
region @t
external @small(i32, i32) -> (i32, i32)
external @mixed(i32, i64, i32, i64, i32, i64, i32) -> (i32, i64, i32)
external @split(i32, i64, i64, i64, i64) -> i64
func @sum(%a: i32, %b: i64, %c: i32, %d: i64, %e: i32) -> i64 {
^e:
  %f = zext.i64 %a
  %g = mul.i64 %b, 3
  %h = zext.i64 %c
  %i = add.i64 %f, %g
  %j = sub.i64 %i, %d
  %k = mul.i64 %j, %h
  %l = zext.i64 %e
  %m = xor.i64 %k, %l
  ret %m
}
func @turn(%t: ptr, %a: i64, %b: i32, %c: i64, %d: i32, %e: i64) -> i64 {
^e:
  %next = load.ptr @t, %t + 12
  tail_call_indirect @sum, %next(%d, %c, %b, %a, %d)
}
func host @by_name(%t: ptr, %a: i32, %b: i64) -> i64 {
^e:
  %c = trunc.i32 %b
  %x, %y = call @small(%a, %c)
  %p, %q, %r = call @mixed(%x, %b, %y, 77, %a, %b, %c)
  %s = call @split(%p, %q, %b, 5, %q)
  %u = call @sum(%r, %s, %x, %q, %y)
  %v = call @turn(%t, %u, %a, %q, %c, %b)
  %w = xor.i64 %v, %s
  ret %w
}
func host @by_address(%t: ptr, %a: i32, %b: i64) -> i64 {
^e:
  %f0 = load.ptr @t, %t
  %f1 = load.ptr @t, %t + 4
  %f2 = load.ptr @t, %t + 8
  %f3 = load.ptr @t, %t + 12
  %f4 = load.ptr @t, %t + 16
  %c = trunc.i32 %b
  %x, %y = call_indirect @small, %f0(%a, %c)
  %p, %q, %r = call_indirect @mixed, %f1(%x, %b, %y, 77, %a, %b, %c)
  %s = call_indirect @split, %f2(%p, %q, %b, 5, %q)
  %u = call_indirect @sum, %f3(%r, %s, %x, %q, %y)
  %v = call_indirect @turn, %f4(%t, %u, %a, %q, %c, %b)
  %w = xor.i64 %v, %s
  ret %w
}
)ir";

void check_indirect_calls(const traits::context_type &context, reloco::allocator_ref alloc) noexcept {
  const ir::module m = read(indirect_calls, 0, alloc);
  const reloco::array<external, 3> externals{
      {{"small", address(make_small)}, {"mixed", address(make_mixed)}, {"split", address(split)}}};
  using type = std::uint64_t (*)(const std::uintptr_t *, std::uint32_t, std::uint64_t);
  for (const bool all : {false, true}) {
    const placed_code<backend> placed = place(context, m, all, externals, 0, alloc);
    const auto at = [&](reloco::string_view name) noexcept { return placed.address(m.find(name).value()); };
    const reloco::array<std::uintptr_t, 5> table{
        {address(make_small), address(make_mixed), address(split), at("sum"), at("turn")}};
    const std::uint64_t expected = reinterpret_cast<type>(at("by_name"))(table.data(), 7, 0x123456789ABCDEFU);
    if (expected == 0U || reinterpret_cast<type>(at("by_address"))(table.data(), 7, 0x123456789ABCDEFU) != expected) {
      fail("a call by address differs from that by name", 0);
    }
  }
}

/// Branches over more code than the short ones of RISC-V reach. The function is `long_function` of make_programs.cpp.
void check_long_function(const traits::context_type &context, reloco::allocator_ref alloc) noexcept {
  const ir::module m = read(long_function, 0, alloc);
  const reloco::array<external, 1> externals{{{"mix", address(microjit_test::mix)}}};
  const placed_code<backend> placed = place(context, m, false, externals, 0, alloc);
  std::uint64_t expected = 5;
  for (std::uint32_t round = 0; round < 3U; ++round) {
    for (std::uint32_t i = 0; i < calls_in_long_function; ++i) {
      expected = microjit_test::mix(i, expected);
    }
  }
  using function = std::uint64_t (*)(std::uint64_t, std::uint32_t);
  if (reinterpret_cast<function>(placed.address(m.find("f").value()))(5, 3) != expected) {
    fail("wrong result of the long function", 0);
  }
}

} // namespace

extern "C" RELOCO_UNSAFE_ATTR(
    "the only definition; startup.c calls it once, after preparing memory") void firmware_main() noexcept {
  RELOCO_UNSAFE("nothing else uses the two memories") {
    reloco::tlsf_allocator_context heap;
    if (!heap.add_pool(reloco::span<std::byte>(heap_memory, sizeof heap_memory))) {
      fail("no heap", 0);
    }
    const reloco::allocator_ref alloc = reloco::allocator_ref::unsynchronized(reloco::tlsf_allocator_tag{}, heap);
    const std::size_t before = heap.free_bytes();
    const traits::context_type context(address(code_memory), sizeof code_memory);
    check_calls(context, alloc);
    check_indirect_calls(context, alloc);
    check_long_function(context, alloc);
    check_edges(context, false, alloc);
    check_edges(context, true, alloc);
    random_numbers random;
    for (const program &p : programs) {
      check(p, context, false, random, alloc);
      check(p, context, true, random, alloc);
    }
    if (context.available() != context.capacity() || heap.free_bytes() != before) {
      fail("memory is missing", 0);
    }
    firmware_print("all programs agree\n");
  }
}
