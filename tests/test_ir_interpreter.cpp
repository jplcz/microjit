// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <microjit/ir/interpreter.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/text.hpp>

#include <reloco/array.hpp>
#include <reloco/default_allocator.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace microjit::ir;
using numbers = std::vector<std::uint64_t>;

module parsed(reloco::string_view text){auto m = parse(text, reloco::default_allocator());
EXPECT_TRUE(m.has_value()) << m.error().line << ": " << m.error().message;
return std::move(m).value();
} // namespace

std::uint64_t address(const void *p) {
  RELOCO_UNSAFE("only the number is used, and the memory outlives the run") {
    return reinterpret_cast<std::uintptr_t>(p);
  }
}

void no_externals(symbol, reloco::span<const std::uint64_t>, reloco::span<std::uint64_t>) noexcept {
  ADD_FAILURE() << "there is no external";
}

/// Runs the function `f` of @p text. The results, or {} if it does not return.
numbers run(reloco::string_view text, const numbers &arguments, outcome expected = outcome::returned) {
  const module m = parsed(text);
  const symbol f = m.find("f").value();
  numbers results(m.symbols()[f.index].shape.result_count);
  interpreter machine(m, no_externals, reloco::default_allocator());
  const auto end = machine.try_call(f, arguments, results, 100000);
  EXPECT_TRUE(end.has_value());
  EXPECT_EQ(end.value(), expected);
  return end.value() == outcome::returned ? results : numbers{};
}

class IrInterpreter : public ::testing::Test {};

TEST_F(IrInterpreter, SumInALoop) {
  EXPECT_EQ(run(R"(profile kernel.1
func @f(%n: i32) -> i64 {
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
})",
                {100}),
            numbers{5050});
}

// The arguments of a block are all read before the first is set.
TEST_F(IrInterpreter, ArgumentsMoveAtOnce) {
  EXPECT_EQ(run(R"(profile kernel.1
func @f(%n: i32) -> (i32, i32) {
^entry:
  br ^loop(1, 2, %n)
^loop(%a: i32, %b: i32, %i: i32):
  %less = sub.i32 %i, 1
  %more = icmp.sgt.i32 %less, 0
  br_if %more, ^loop(%b, %a, %less), ^done
^done:
  ret %a, %b
})",
                {4}),
            (numbers{2, 1}));
}

TEST_F(IrInterpreter, CallsAndTailCalls) {
  const std::string text = R"(profile kernel.1
func @f(%n: i32) -> i32 {
^e:
  %a = call @factorial(%n, 1)
  %b = call @factorial(3, %a)
  ret %b
}
func @factorial(%n: i32, %product: i32) -> i32 {
^e:
  %last = icmp.ule.i32 %n, 1
  br_if %last, ^done, ^again
^again:
  %p = mul.i32 %product, %n
  %m = sub.i32 %n, 1
  tail_call @factorial(%m, %p)
^done:
  ret %product
})";
  EXPECT_EQ(run(text, {5}), numbers{720});
}

TEST_F(IrInterpreter, EndsWithoutReturning) {
  run("profile kernel.1 func @f() { ^e: trap }", {}, outcome::trapped);
  run("profile kernel.1 func @f() { ^e: br ^l ^l: br ^l }", {}, outcome::out_of_steps);
  // Endless recursion ends with the steps, and does not use the stack of the host.
  run("profile kernel.1 func @f() { ^e: call @f() ret }", {}, outcome::out_of_steps);
}

TEST_F(IrInterpreter, OperationsWithFlags) {
  EXPECT_EQ(run(R"(profile kernel.1
func @f(%a: i32, %b: i32) -> (i32, i1, i32, i1, i32, i1, i32) {
^e:
  %s, %carry = add_carry.i32 %a, %b, 1
  %d, %borrow = sub_borrow.i32 %a, %b, 0
  %o, %over = sadd_overflow.i32 %a, %b
  %q = select.i32 %carry, %a, %b
  ret %s, %carry, %d, %borrow, %o, %over, %q
})",
                {0xFFFFFFFFU, 0x80000000U}),
            (numbers{0x80000000U, 1, 0x7FFFFFFFU, 0, 0x7FFFFFFFU, 1, 0xFFFFFFFFU}));
}

TEST_F(IrInterpreter, MemoryInBothByteOrders) {
  std::vector<std::uint8_t> memory{1, 2, 3, 4, 5, 6, 7, 8, 9};
  EXPECT_EQ(run(R"(profile kernel.1
region @m
func @f(%p: ptr) -> (i32, i32, i16, i64, i32) {
^e:
  %l = load.i32 @m, %p + 1, le
  %b = load.i32 @m, %p + 1, be, volatile
  %q = ptradd %p, i32 8
  %h = load.i16 @m, %q + -2, be
  %w = load.i64 @m, %p, le, volatile
  store.i32 @m, 0xa1b2c3d4, %p, be
  %back = ptradd_s %q, i32 -8
  %s = load.i32 @m, %back, le
  ret %l, %b, %h, %w, %s
})",
                {address(memory.data())}),
            (numbers{0x05040302U, 0x02030405U, 0x0708U, 0x0807060504030201U, 0xD4C3B2A1U}));
}

TEST_F(IrInterpreter, SlowPaths) {
  const std::string text = R"(profile kernel.1
region @m
func @f(%p: ptr, %fast: i1) -> (i32, i32) {
^e:
  %v = load.i32 @m, %p, when %fast, else ^slow(5)
  %w = detour.i32 %fast, %v, ^slow(%v)
  store.i32 @m, %w, %p, when %fast, else ^nothing
  ret %v, %w
slow ^slow(%n: i32) -> i32:
  %d = mul.i32 %n, 2
  resume %d
slow ^nothing:
  resume
})";
  std::vector<std::uint32_t> memory{7};
  EXPECT_EQ(run(text, {address(memory.data()), 1}), (numbers{7, 7}));
  EXPECT_EQ(run(text, {0, 0}), (numbers{10, 20})); // an access that is not made does no harm
}

// Each call has its own memory, which stays where it is while more calls are made.
TEST_F(IrInterpreter, StackSlots) {
  const std::string text = R"(profile kernel.1
region @s
func @f(%n: i32) -> i32 {
^e:
  %one = stack_slot 1, align 1
  %a = stack_slot 12, align 8
  %b = stack_slot 4, align 16
  store.i8 @s, 1, %one
  store.i32 @s, %n, %a
  store.i32 @s, 5, %b
  %more = icmp.ne.i32 %n, 0
  br_if %more, ^deeper, ^end(0)
^deeper:
  %m = sub.i32 %n, 1
  %below = call @f(%m)
  br ^end(%below)
^end(%r: i32):
  %x = load.i32 @s, %a
  %y = load.i32 @s, %b
  %na = ptrtoint.i32 %a
  %nb = ptrtoint.i32 %b
  %ra = and.i32 %na, 7
  %rb = and.i32 %nb, 15
  %s1 = add.i32 %x, %y
  %s2 = add.i32 %s1, %ra
  %s3 = add.i32 %s2, %rb
  %s4 = add.i32 %s3, %r
  ret %s4
})";
  EXPECT_EQ(run(text, {100}), (numbers{100U * 101U / 2U + 101U * 5U}));
}

TEST_F(IrInterpreter, AddressesAsNumbers) {
  const std::string text = R"(profile kernel.1
func @f(%p: ptr, %n: i8) -> (i8, i1, ptr, ptr) {
^e:
  %a = ptrtoint.i8 %p
  %b = ptrtoint.i1 %p
  %c = ptrtoint.i64 %p
  %d = inttoptr %c
  %e = inttoptr %n
  ret %a, %b, %d, %e
})";
  EXPECT_EQ(run(text, {0x12345679, 0xF0}), (numbers{0x79, 1, 0x12345679, 0xF0}));
}

TEST_F(IrInterpreter, Links) {
  const module m = parsed(R"(profile kernel.1
link @next = @one
func @f(%n: i32) -> i32 { ^e: %x = call @next(%n) %y = add.i32 %x, 100 ret %y }
func @g(%n: i32) -> i32 { ^e: tail_call @next(%n) }
func @one(%n: i32) -> i32 { ^e: %x = add.i32 %n, 1 ret %x }
func @two(%n: i32) -> i32 { ^e: %x = add.i32 %n, 2 ret %x }
func @wide(%n: i64) -> i32 { ^e: ret 0 }
)");
  const auto calls = [&](const std::string &name, std::uint64_t to) {
    numbers addresses(m.symbols().size());
    addresses.at(m.find("two").value().index) = 1002;
    addresses.at(m.find("wide").value().index) = 1003;
    addresses.at(m.find("next").value().index) = to;
    interpreter machine(m, no_externals, reloco::default_allocator());
    machine.set_addresses(addresses);
    numbers results(1);
    const numbers arguments{7};
    const auto end = machine.try_call(m.find(name).value(), arguments, results, 100);
    return end ? static_cast<int>(results.at(0)) : -1;
  };
  EXPECT_EQ(calls("f", 0), 108);
  EXPECT_EQ(calls("g", 0), 8);
  EXPECT_EQ(calls("f", 1002), 109);
  EXPECT_EQ(calls("g", 1002), 9);
  EXPECT_EQ(calls("g", 1003), -1);
  EXPECT_EQ(calls("g", 5), -1);
  EXPECT_EQ(calls("next", 0), -1);
}

TEST_F(IrInterpreter, IndirectCalls) {
  const module m = parsed(R"(profile kernel.1
external @twice(i32) -> i32
external @c(i32) -> i32
func @f(%to: ptr, %n: i32) -> i32 { ^e: %x = call_indirect @one, %to(%n) %y = add.i32 %x, 100 ret %y }
func @g(%to: ptr, %n: i32) -> i32 { ^e: tail_call_indirect @one, %to(%n) }
func @h(%to: ptr, %n: i32) -> i32 { ^e: %x = call_indirect @c, %to(%n) ret %x }
func @one(%n: i32) -> i32 { ^e: %x = add.i32 %n, 1 ret %x }
func @two(%n: i32) -> i32 { ^e: %x = add.i32 %n, 2 ret %x }
func @wide(%n: i64) -> i32 { ^e: ret 0 }
func host @back(%n: i32) -> i32 { ^e: %x = add.i32 %n, 3 ret %x }
)");
  auto engine = [&](symbol callee, reloco::span<const std::uint64_t> given, reloco::span<std::uint64_t> results) {
    EXPECT_EQ(callee, m.find("twice").value());
    results[0] = 2U * given[0];
  };
  numbers addresses(m.symbols().size());
  std::uint64_t next = 1000;
  for (const std::string &name :
       {std::string("twice"), std::string("one"), std::string("two"), std::string("wide"), std::string("back")}) {
    addresses.at(m.find(name).value().index) = next++;
  }
  interpreter machine(m, engine, reloco::default_allocator());
  machine.set_addresses(addresses);
  auto calls = [&](const std::string &name, std::uint64_t to) {
    numbers results(1);
    const numbers arguments{to, 7};
    const auto end = machine.try_call(m.find(name).value(), arguments, results, 100);
    return end ? static_cast<int>(results.at(0)) : -1;
  };
  EXPECT_EQ(calls("f", 1001), 108);
  EXPECT_EQ(calls("f", 1002), 109);
  EXPECT_EQ(calls("g", 1002), 9);
  EXPECT_EQ(calls("h", 1000), 14);
  EXPECT_EQ(calls("h", 1004), 10); // C++ may call it, and so may what calls like C++
  EXPECT_EQ(calls("f", 1003), -1); // takes something else
  EXPECT_EQ(calls("f", 1000), -1); // is called in another way
  EXPECT_EQ(calls("h", 1001), -1);
  EXPECT_EQ(calls("g", 0), -1);
  EXPECT_EQ(calls("g", 5), -1);
}

TEST_F(IrInterpreter, RefusesOtherNumbersOfArguments) {
  const module m = parsed("profile kernel.1 external @x() func @f(%a: i32) { ^e: ret }");
  interpreter machine(m, no_externals, reloco::default_allocator());
  EXPECT_FALSE(machine.try_call(m.find("f").value(), {}, {}, 10).has_value());
  EXPECT_FALSE(machine.try_call(m.find("x").value(), {}, {}, 10).has_value());
  EXPECT_FALSE(machine.try_call(symbol{99}, {}, {}, 10).has_value());
}

/// The examples of the design document.
std::string example(std::size_t index) {
  std::ifstream file(MICROJIT_TEST_DOCUMENT);
  std::string found;
  std::string before;
  bool inside = false;
  for (std::string line; std::getline(file, line); before = line) {
    if (!inside && before == "```" && line.rfind("profile ", 0) == 0U) {
      inside = index == 0U;
      --index;
    } else if (line == "```") {
      inside = false;
    }
    found += inside ? line + "\n" : "";
  }
  return found;
}

// lw a0, 4(a1); addi a0, a0, 1; sw a0, 4(a1); bne a0, a2, back: against the same loop in C++.
TEST_F(IrInterpreter, RecompiledLoopOfTheDocument) {
  const std::string text = example(0);
  const module m = parsed(text);
  const symbol f = m.find("rv32_10000040").value();
  interpreter machine(m, no_externals, reloco::default_allocator());
  std::mt19937 generator(4);
  auto random = [&generator] { return static_cast<std::uint32_t>(generator()); };
  std::vector<int> reasons(3);
  for (int round = 0; round < 3000 && !HasFailure(); ++round) {
    std::vector<std::uint32_t> context(69);
    std::vector<std::uint32_t> memory(0x4000);
    std::vector<std::uint8_t> map(0x100);
    const std::uint32_t index = random() % 0x4000U;
    std::uint32_t a1 = 0x10000000U + 4U * index - 4U;
    a1 += random() % 8U == 0U ? random() % 4U : 0U;
    a1 += random() % 8U == 0U ? 0x40000U : 0U;
    memory.at(index) = random() % 100U;
    map.at(index * 4U >> 8U) = random() % 8U == 0U ? 1U : 0U;
    context.at(10) = random();
    context.at(11) = a1;
    context.at(12) = memory.at(index) + 1U + random() % 20U;
    context.at(68) = 1U + random() % 60U;

    // The model: one instruction at a time.
    std::uint32_t a0 = context.at(10);
    std::uint32_t word = memory.at(index);
    std::uint32_t left = context.at(68);
    std::uint32_t pc = 0x10000040U;
    std::uint32_t why = 0;
    const std::uint32_t offset = a1 + 4U - 0x10000000U;
    const bool good = offset <= 0xFFFCU && offset % 4U == 0U;
    for (;;) {
      if (!good) {
        why = 1;
        break;
      }
      a0 = word + 1U;
      word = a0;
      if (map.at(offset >> 8U) != 0U) {
        left -= 3U;
        pc = 0x1000004CU;
        why = 2;
        break;
      }
      left -= 4U;
      if (a0 == context.at(12)) {
        pc = 0x10000050U;
        break;
      }
      if (static_cast<std::int32_t>(left) <= 0) {
        break;
      }
    }

    const numbers arguments{address(context.data()), address(memory.data()), address(map.data())};
    numbers results(2);
    const auto end = machine.try_call(f, arguments, results, 100000);
    ASSERT_TRUE(end.has_value());
    EXPECT_EQ(end.value(), outcome::returned);
    EXPECT_EQ(results, (numbers{pc, why}));
    EXPECT_EQ(context.at(10), a0);
    EXPECT_EQ(context.at(68), left);
    EXPECT_EQ(memory.at(index), word);
    ++reasons.at(why);
  }
  for (const int count : reasons) {
    EXPECT_GT(count, 100);
  }
}

// lw a0, 0(a1); addi a0, a0, 1; sw a0, 0(a1), where a1 may point to a device: the engine does the access.
TEST_F(IrInterpreter, DeviceOfTheDocument) {
  const std::string text = example(1);
  const module m = parsed(text);
  const symbol f = m.find("rv32_device").value();
  const symbol read = m.find("engine_read").value();
  for (const bool device : {false, true}) {
    for (std::uint64_t stop_at = 0; stop_at < 3U; ++stop_at) { // never, at the read, at the write
      std::vector<std::uint32_t> context(70);
      std::vector<std::uint32_t> memory{41};
      context.at(11) = device ? 0x40000000U : 0x10000000U;
      numbers seen;
      auto engine = [&](symbol callee, reloco::span<const std::uint64_t> arguments,
                        reloco::span<std::uint64_t> results) noexcept {
        seen.push_back(arguments[1]);
        seen.push_back(arguments[2]);
        if (callee == read) {
          results[0] = 99;
          results[1] = stop_at == 1U ? 1U : 0U;
        } else {
          results[0] = stop_at == 2U ? 1U : 0U;
        }
      };
      const numbers arguments{address(context.data()), address(memory.data())};
      numbers results(2);
      {
        interpreter machine(m, engine, reloco::default_allocator());
        const auto end = machine.try_call(f, arguments, results, 1000);
        ASSERT_TRUE(end.has_value());
        EXPECT_EQ(end.value(), outcome::returned);
      }
      if (!device) {
        EXPECT_EQ(seen, numbers{});
        EXPECT_EQ(memory.at(0), 42U);
        EXPECT_EQ(context.at(10), 42U);
        EXPECT_EQ(results, (numbers{0x1000004CU, 0}));
      } else if (stop_at == 1U) {
        EXPECT_EQ(seen, (numbers{0x40000000U, 4}));
        EXPECT_EQ(results, (numbers{0x10000040U, 3}));
        EXPECT_EQ(context.at(10), 0U);
      } else {
        EXPECT_EQ(seen, (numbers{0x40000000U, 4, 0x40000000U, 100}));
        EXPECT_EQ(context.at(10), 100U);
        EXPECT_EQ(results, stop_at == 0U ? (numbers{0x1000004CU, 0}) : (numbers{0x10000048U, 3}));
      }
    }
  }
}

TEST_F(IrInterpreter, Atomics) {
  std::vector<std::uint32_t> memory{5, 7};
  const std::uint64_t at = address(memory.data());
  const std::string start = "profile kernel.1 region @m func @f(%p: ptr, %c: i1) -> (i32, i32, i1) {\n^e:\n";
  const auto f = [&](const std::string &body, const numbers &arguments) {
    const std::string text = start + body;
    return run(text, arguments);
  };
  EXPECT_EQ(
      f("%a = atomic_rmw.add.i32 @m, 3, %p, relaxed %b = atomic_load.i32 @m, %p, seq_cst ret %a, %b, 0 }", {at, 1}),
      (numbers{5, 8, 0}));
  EXPECT_EQ(f("%a, %d = atomic_cmpxchg.i32 @m, 7, 9, %p + 4, acq_rel ret %a, 0, %d }", {at, 1}), (numbers{7, 0, 1}));
  EXPECT_EQ(memory.at(1), 9U);
  EXPECT_EQ(f("%a, %d = atomic_cmpxchg.i32 @m, 7, 1, %p + 4, acq_rel ret %a, 0, %d }", {at, 1}), (numbers{9, 0, 0}));
  EXPECT_EQ(memory.at(1), 9U);
  // Neither the memory nor the pointer is used where the engine is asked.
  const std::string asks = start + "%a, %d = atomic_cmpxchg.i32 @m, 9, 1, %p, relaxed, when %c, else ^s(4)\n"
                                   "%b = atomic_rmw.xor.i32 @m, 1, %p, relaxed, when %c, else ^t()\n"
                                   "atomic_store.i32 @m, 1, %p, seq_cst, when %c, else ^u() ret %a, %b, %d\n"
                                   "slow ^s(%x: i32) -> (i32, i1): resume %x, 1\n"
                                   "slow ^t() -> i32: resume 6\nslow ^u(): resume }";
  EXPECT_EQ(run(asks, {0, 0}), (numbers{4, 6, 1}));
  EXPECT_EQ(memory, (std::vector<std::uint32_t>{8, 9}));
  // An address that is no multiple of the size is a mistake that is found.
  const module m = parsed("profile kernel.1 region @m func @f(%p: ptr) -> i32 { ^e: %a = atomic_load.i32 @m, %p, "
                          "relaxed ret %a }");
  interpreter machine(m, no_externals, reloco::default_allocator());
  numbers results(1);
  const numbers odd{at + 2U};
  const auto end = machine.try_call(m.find("f").value(), odd, results, 100);
  ASSERT_FALSE(end.has_value());
  EXPECT_EQ(end.error(), reloco::error::invalid_argument);
}

} // namespace
