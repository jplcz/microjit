// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "program_runner.hpp"
#include "random_variables.hpp"

#include <microjit/ir/builder.hpp>
#include <microjit/ir/interpreter.hpp>
#include <microjit/ir/lower_long.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/optimizer.hpp>

#include <reloco/default_allocator.hpp>
#include <reloco/span.hpp>
#include <reloco/stack_allocator.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace microjit::ir;
using types = std::vector<type>;
using numbers = std::vector<std::uint64_t>;

module empty(const limits &most = {}) {
  return module::try_create(reloco::default_allocator(), profiles::kernel_1, {}, most).value();
} // namespace

void no_externals(symbol, reloco::span<const std::uint64_t>, reloco::span<std::uint64_t>) noexcept {
  ADD_FAILURE() << "there is no external";
}

std::uint64_t result_of(const module &m, const numbers &arguments) {
  interpreter machine(m, no_externals, reloco::default_allocator());
  numbers results(1);
  const auto end = machine.try_call(m.find("f").value(), arguments, results, 1000000);
  EXPECT_TRUE(end.has_value() && end.value() == outcome::returned);
  return results.at(0);
}

class IrVariables : public ::testing::Test {
protected:
  module m = empty();

  symbol add(const types &parameters, const types &results) {
    return m.try_add_function("f", parameters, results).value();
  }
  static const char *RELOCO_STATIC_STR wrong(builder &build) {
    const auto done = build.finish();
    return done ? "fine" : done.error().message;
  }
  [[nodiscard]] std::uint32_t parameters_of(block b) const {
    return m.functions()[0].blocks()[b.index].shape.parameter_count;
  }
};

TEST_F(IrVariables, SumInALoop) {
  const symbol self = add({type::i32}, {type::i32});
  builder build(m, self);
  const variable sum = build.declare(type::i32);
  const variable left = build.declare(type::i32);
  const variable step = build.declare(type::i32);
  const block loop = build.add_block();
  const block done = build.add_block();
  const value zero = build.constant(type::i32, 0);
  build.set(sum, zero);
  build.set(left, build.parameter(0));
  const value n1 = build.constant(type::i32, 1);
  build.set(step, n1);
  build.br(loop);
  build.switch_to(done); // before the ways to it are there
  const value result = build.get(sum);
  build.ret({result});
  build.switch_to(loop);
  const value n = build.get(left);
  const value before = build.get(sum);
  const value n2 = build.get(step);
  const value less = build.integer(int_op::sub, n, n2);
  const value n3 = build.integer(int_op::add, before, n);
  build.set(sum, n3);
  build.set(left, less);
  const value more = build.icmp(int_cond::ne, less, zero);
  build.br_if(more, loop, {}, done, {});
  EXPECT_STREQ(wrong(build), "fine");
  EXPECT_STREQ(wrong(build), "fine"); // once more
  EXPECT_EQ(parameters_of(loop), 2U); // `step` never changes
  EXPECT_EQ(parameters_of(done), 0U); // there is one way to it
  EXPECT_EQ(result_of(m, {100}), 5050U);
}

TEST_F(IrVariables, ValuesWhereAnExitIsTaken) {
  const symbol self = add({type::i1, type::i1}, {type::i32});
  builder build(m, self);
  const variable v = build.declare(type::i32);
  const variable same = build.declare(type::i32);
  const block leave = build.add_block(block_kind::exit);
  const value n1 = build.constant(type::i32, 100);
  build.set(same, n1);
  const value n2 = build.constant(type::i32, 1);
  build.set(v, n2);
  build.guard(build.parameter(0), leave, {});
  const value n3 = build.constant(type::i32, 2);
  build.set(v, n3);
  const value n4 = build.constant(type::i32, 3);
  build.set(v, n4);
  build.guard(build.parameter(1), leave, {});
  const value n5 = build.constant(type::i32, 4);
  build.set(v, n5);
  const value end = build.get(v);
  build.ret({end});
  build.switch_to(leave);
  const value got = build.get(v);
  const value n6 = build.get(same);
  const value sum = build.integer(int_op::add, got, n6);
  build.ret({sum});
  EXPECT_STREQ(wrong(build), "fine");
  EXPECT_EQ(parameters_of(leave), 1U); // the other is a constant
  EXPECT_EQ(result_of(m, {0, 1}), 101U);
  EXPECT_EQ(result_of(m, {1, 0}), 103U);
  EXPECT_EQ(result_of(m, {1, 1}), 4U);
}

// An exit block only uses what it is given, so it needs a parameter also for a value that is always the same.
TEST_F(IrVariables, ExitWithOneWay) {
  const symbol self = add({type::i32, type::i1}, {type::i32});
  builder build(m, self);
  const variable v = build.declare(type::i32);
  const types word{type::i32};
  const block leave = build.add_block(block_kind::exit, word);
  const value n1 = build.integer(int_op::add, build.parameter(0), build.parameter(0));
  build.set(v, n1);
  const value five = build.constant(type::i32, 5);
  build.guard(build.parameter(1), leave, {five});
  build.ret({five});
  build.switch_to(leave);
  const value given = build.parameter(leave, 0);
  const value n2 = build.get(v);
  const value sum = build.integer(int_op::add, given, n2);
  build.ret({sum});
  EXPECT_STREQ(wrong(build), "fine");
  EXPECT_EQ(parameters_of(leave), 2U);
  EXPECT_EQ(result_of(m, {7, 0}), 19U);
}

TEST_F(IrVariables, SlowBlock) {
  const symbol self = add({type::i32, type::i1}, {type::i32});
  builder build(m, self);
  const variable v = build.declare(type::i32);
  const types word{type::i32};
  const block slow = build.add_block(block_kind::slow, {}, word);
  build.set(v, build.parameter(0));
  const value nine = build.constant(type::i32, 9);
  const value got = build.detour(build.parameter(1), nine, slow, {});
  const value n1 = build.get(v);
  const value sum = build.integer(int_op::add, got, n1); // not what the slow block sets
  build.ret({sum});
  build.switch_to(slow);
  const value before = build.get(v);
  const value n2 = build.integer(int_op::mul, before, nine);
  build.set(v, n2);
  const value after = build.get(v);
  build.resume({after});
  EXPECT_STREQ(wrong(build), "fine");
  EXPECT_EQ(result_of(m, {5, 0}), 50U);
  EXPECT_EQ(result_of(m, {5, 1}), 14U);
}

// That no block needs a parameter only shows once all others have been looked at.
TEST_F(IrVariables, NeverChangesInManyLoops) {
  const symbol self = add({type::i32, type::i1}, {type::i32});
  builder build(m, self);
  const variable v = build.declare(type::i32);
  const value argument = build.parameter(0);
  const value condition = build.parameter(1);
  build.set(v, argument);
  const block left = build.add_block();
  const block right = build.add_block();
  const block done = build.add_block();
  build.br_if(condition, left, {}, right, {});
  for (const block side : {left, right}) {
    const block second = build.add_block();
    build.switch_to(side);
    build.br_if(condition, second, {}, side, {});
    build.switch_to(second);
    build.br_if(condition, done, {}, second, {});
  }
  build.switch_to(done);
  const value end = build.get(v);
  build.ret({end});
  EXPECT_STREQ(wrong(build), "fine");
  for (std::uint32_t b = 1; b < m.functions()[0].blocks().size(); ++b) {
    EXPECT_EQ(parameters_of(block{b}), 0U) << b;
  }
  EXPECT_EQ(result_of(m, {5, 1}), 5U);
}

TEST_F(IrVariables, SlowBlockWithAnotherResult) {
  const symbol self = add({type::i64, type::i1}, {type::i64});
  builder build(m, self);
  const variable v = build.declare(type::i32);
  const types wide{type::i64};
  const block slow = build.add_block(block_kind::slow, wide, wide);
  const value number = build.trunc(type::i32, build.parameter(0));
  build.set(v, number);
  const value got = build.detour(build.parameter(1), build.parameter(0), slow, {build.parameter(0)});
  build.ret({got});
  build.switch_to(slow);
  const value low = build.get(v);
  const value low_wide = build.zext(type::i64, low);
  const value sum = build.integer(int_op::add, low_wide, build.parameter(slow, 0));
  build.resume({sum});
  EXPECT_STREQ(wrong(build), "fine");
  EXPECT_EQ(result_of(m, {0x100000005U, 0}), 0x10000000AU);
}

TEST_F(IrVariables, BlocksThatNothingReaches) {
  const symbol self = add({type::i32}, {type::i32});
  builder build(m, self);
  const variable v = build.declare(type::i32);
  const block first = build.add_block();
  const block second = build.add_block();
  const block done = build.add_block();
  const block leave = build.add_block(block_kind::exit);
  build.set(v, build.parameter(0));
  build.br(done);
  build.switch_to(first); // these two go round
  build.br(second);
  build.switch_to(second);
  const value n1 = build.get(v);
  const value more = build.icmp(int_cond::ne, n1, build.parameter(0));
  build.br_if(more, first, {}, done, {});
  build.switch_to(done);
  const value end = build.get(v);
  build.ret({end});
  build.switch_to(leave);
  const value nothing = build.get(v);
  build.ret({nothing});
  EXPECT_STREQ(wrong(build), "fine");
  EXPECT_EQ(result_of(m, {8}), 8U);
}

TEST_F(IrVariables, ReadBeforeSet) {
  const symbol self = add({type::i1}, {type::i32});
  builder build(m, self);
  const variable v = build.declare(type::i32);
  const block sets = build.add_block();
  const block between = build.add_block();
  const block reads = build.add_block();
  build.br_if(build.parameter(0), sets, {}, between, {});
  build.switch_to(sets);
  const value n1 = build.constant(type::i32, 1);
  build.set(v, n1);
  build.br(between);
  build.switch_to(between);
  build.br(reads);
  build.switch_to(reads);
  const value got = build.get(v);
  build.ret({got});
  const auto done = build.finish();
  ASSERT_FALSE(done.has_value());
  EXPECT_STREQ(done.error().message, "a variable is read that may not have been set");
  EXPECT_EQ(done.error().block_index, reads.index);
}

TEST_F(IrVariables, RefusesMistakes) {
  const auto refuses = [](const char *message, auto fill) {
    module own = empty();
    const types word{type::i32};
    const symbol self = own.try_add_function("f", word, {}).value();
    builder build(own, self);
    fill(build);
    EXPECT_STREQ(wrong(build), message);
  };
  refuses("not a variable of this function", [](builder &b) { static_cast<void>(b.get(variable{0})); });
  refuses("not a variable of this function", [](builder &b) { b.set(variable{}, b.parameter(0)); });
  refuses("the type is not in the module's profile", [](builder &b) { static_cast<void>(b.declare(type::f32)); });
  refuses("a variable is set to a value of another type", [](builder &b) {
    const variable v = b.declare(type::i64);
    b.set(v, b.parameter(0));
  });
  refuses("an operand is not a value of this function", [](builder &b) {
    const variable v = b.declare(type::i64);
    b.set(v, value{});
  });
  refuses("the block has ended already", [](builder &b) {
    const variable v = b.declare(type::i32);
    b.ret();
    b.set(v, b.parameter(0));
  });
  refuses("a variable is read that may not have been set", [](builder &b) {
    const variable v = b.declare(type::i32);
    static_cast<void>(b.get(v));
    b.ret();
  });
  refuses("a block needs too many parameters for its variables", [](builder &b) {
    const block loop = b.add_block();
    std::vector<variable> all;
    for (std::uint32_t i = 0; i < 257; ++i) {
      const variable v = b.declare(type::i32);
      const value n1 = b.constant(type::i32, i);
      b.set(v, n1);
      all.push_back(v);
    }
    b.br(loop);
    b.switch_to(loop);
    for (const variable v : all) {
      const value before = b.get(v);
      const value n2 = b.unary(int_unary_op::neg, before);
      b.set(v, n2);
    }
    b.br(loop);
  });
}

// A switch passes the variables once for each case.
TEST_F(IrVariables, TooManyOperands) {
  const symbol self = add({type::i32}, {});
  builder build(m, self);
  const block loop = build.add_block();
  const value argument = build.parameter(0);
  std::vector<variable> all;
  for (std::uint32_t i = 0; i < 250; ++i) {
    const variable v = build.declare(type::i32);
    build.set(v, argument);
    all.push_back(v);
  }
  build.br(loop);
  build.switch_to(loop);
  for (const variable v : all) {
    const value before = build.get(v);
    const value after = build.unary(int_unary_op::neg, before);
    build.set(v, after);
  }
  build.begin_switch(argument, loop);
  for (std::uint32_t i = 0; i < 300; ++i) {
    build.add_case(i, loop);
  }
  build.end_switch();
  EXPECT_STREQ(wrong(build), "too many operands");
}

TEST_F(IrVariables, Limits) {
  limits few;
  few.instructions = 100;
  // As many blocks after each other as there are variables, each of which is read at the end.
  module own = empty(few);
  const types word{type::i32};
  const symbol self = own.try_add_function("f", word, {}).value();
  builder build(own, self);
  std::vector<variable> all;
  for (std::uint32_t i = 0; i < 60; ++i) {
    const variable v = build.declare(type::i32);
    build.set(v, build.parameter(0));
    all.push_back(v);
  }
  for (std::uint32_t i = 0; i < 60; ++i) {
    const block next = build.add_block();
    build.br(next);
    build.switch_to(next);
  }
  for (const variable v : all) {
    static_cast<void>(build.get(v));
  }
  build.ret();
  EXPECT_STREQ(wrong(build), "the function is too large");

  module other = empty(few);
  const symbol second = other.try_add_function("f", word, {}).value();
  builder again(other, second);
  const variable v = again.declare(type::i32);
  for (std::uint32_t i = 0; i < 10000; ++i) {
    again.set(v, again.parameter(0));
  }
  EXPECT_FALSE(again.ok());
}

// Long functions must not take long: the time is linear in the number of blocks, sets and exits.
TEST_F(IrVariables, LongFunction) {
  const symbol self = add({type::i32}, {type::i32});
  builder build(m, self);
  const variable pc = build.declare(type::i32);
  const variable sum = build.declare(type::i32);
  const block leave = build.add_block(block_kind::exit);
  const value zero = build.constant(type::i32, 0);
  build.set(sum, build.parameter(0));
  for (std::uint32_t i = 0; i < 50000; ++i) {
    const value n1 = build.constant(type::i32, i);
    build.set(pc, n1);
    const value before = build.get(sum);
    const value now = build.get(pc);
    const value n2 = build.integer(int_op::add, before, now);
    build.set(sum, n2);
    if (i % 10U == 0U) {
      const value n3 = build.get(sum);
      const value fine = build.icmp(int_cond::ne, n3, zero);
      build.guard(fine, leave, {});
    }
    if (i % 25U == 0U) {
      const block next = build.add_block();
      build.br(next);
      build.switch_to(next);
    }
  }
  const value end = build.get(sum);
  build.ret({end});
  build.switch_to(leave);
  const value where = build.get(pc);
  build.ret({where});
  EXPECT_STREQ(wrong(build), "fine");
  EXPECT_EQ(result_of(m, {1}), 1249975001U);
  EXPECT_EQ(result_of(m, {std::uint64_t{0xFFFFFFFFU} - 54U}), 10U);
}

TEST_F(IrVariables, MemoryRunsOut) {
  const microjit_test::variable_program program(7);
  std::size_t failed = 0;
  std::size_t done = 0;
  for (std::size_t size = 1024; size <= 98304U; size += 64) {
    std::vector<std::byte> memory(size);
    RELOCO_UNSAFE("only this module uses the memory, which outlives it") {
      reloco::stack_allocator small(reloco::stack_allocator_context(memory.data(), memory.size()));
      module own = module::try_create(small.ref(), profiles::kernel_1).value();
      const std::string result = program.has_room(own) ? program.build(own, 7) : "out of memory";
      EXPECT_TRUE(result == "fine" || result.find("memory") != std::string::npos) << result;
      ++(result == "fine" ? done : failed);
    }
  }
  EXPECT_GT(failed, 50U);
  EXPECT_GT(done, 50U);
}

TEST_F(IrVariables, RandomPrograms) {
  const microjit_test::seeds chosen = microjit_test::seeds_to_test(1500);
  std::uint32_t parameters = 0;
  for (std::uint32_t i = 0; i < chosen.count; ++i) {
    const std::uint32_t seed = chosen.first + i;
    const microjit_test::variable_program program(seed);
    module plain = empty();
    module better = empty();
    ASSERT_STREQ(program.build(plain, seed), "fine") << "seed " << seed;
    ASSERT_STREQ(program.build(better, seed + 1U), "fine") << "seed " << seed;
    ASSERT_TRUE(try_optimize(better, reloco::default_allocator()).has_value());
    const auto halves = try_lower_long(plain, reloco::default_allocator());
    ASSERT_TRUE(halves.has_value());
    for (const block_info &b : plain.functions()[0].blocks()) {
      parameters += b.shape.parameter_count;
    }
    std::mt19937_64 random(seed);
    for (int round = 0; round < 6; ++round) {
      const numbers arguments{random(), random() % 8U, random() % 3U};
      const std::uint64_t expected = program.run(arguments);
      EXPECT_EQ(result_of(plain, arguments), expected);
      EXPECT_EQ(result_of(better, arguments), expected) << "optimized";
      ASSERT_FALSE(::testing::Test::HasFailure()) << "seed " << seed << ", round " << round;
    }
  }
  EXPECT_GT(parameters, chosen.count);
}

} // namespace
