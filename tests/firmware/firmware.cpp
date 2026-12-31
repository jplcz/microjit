// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// A program for a Cortex-M without any system: it reads IR, compiles it, and runs the code from RAM, and compares that
// with the interpreter. A timer interrupts it all the time, and the CPU is told to fault on a division by 0. startup.c
// has what is needed to run without a system.

#include "../program_externals.hpp"

#include <microjit/codegen/placement.hpp>
#include <microjit/codegen/thumb.hpp>
#include <microjit/ir/interpreter.hpp>
#include <microjit/ir/optimizer.hpp>
#include <microjit/ir/text.hpp>
#include <microjit/os/flat_memory.hpp>

#include <reloco/allocator.hpp>
#include <reloco/array.hpp>
#include <reloco/default_allocator.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>
#include <reloco/tlsf_allocator.hpp>
#include <reloco/value_ref.hpp>

#include <cstddef>
#include <cstdint>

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

// --- The test ---

struct program {
  std::uint32_t seed;
  const char *text;
};
#include "programs.inc"

template <class T> std::uintptr_t address(T *p) noexcept { return reinterpret_cast<std::uintptr_t>(p); }

using numbers = reloco::array<std::uint64_t, 7>;
struct state {
  two_words results{};
  reloco::array<unsigned char, 352> bytes{};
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

void check(const program &p, const traits::context_type &context, bool optimize, random_numbers &random,
           reloco::allocator_ref alloc) noexcept {
  reloco::string_view text;
  RELOCO_UNSAFE("a literal of programs.inc") { text = reloco::string_view(p.text, __builtin_strlen(p.text)); }
  auto read = ir::parse(text, alloc);
  if (!read) {
    fail("cannot parse", p.seed);
  }
  ir::module &m = read.value();
  if (optimize && !ir::try_optimize(m, alloc)) {
    fail("cannot optimize", p.seed);
  }
  const auto code = try_compile_thumb(m, alloc);
  if (!code) {
    fail(code.error().message, p.seed);
  }
  reloco::vector<std::uintptr_t> externals(alloc);
  if (!externals.try_resize(m.symbols().size(), std::uintptr_t{0})) {
    fail("out of memory", p.seed);
  }
  externals[m.find("mix").value().index] = address(microjit_test::mix);
  externals[m.find("many").value().index] = address(microjit_test::many);
  externals[m.find("touch").value().index] = address(microjit_test::touch);
  externals[m.find("look").value().index] = address(microjit_test::look);
  const auto placed = placed_code<backend>::try_place(context, code.value(), externals);
  if (!placed) {
    fail("cannot place", p.seed);
  }
  using function = two_words (*)(unsigned char *, std::uint64_t, std::uint64_t, std::uint32_t, std::uint16_t,
                                 std::uint8_t, bool, std::uint64_t);
  const auto f = reinterpret_cast<function>(placed.value().address(m.find("f").value()));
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

} // namespace

// reloco's containers pass this on to elements that would allocate, even if they were given an allocator. None here
// does, so this is a handle without an allocator.
reloco::allocator_ref reloco::reloco_global_alloc::default_allocator() noexcept { return {}; }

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
