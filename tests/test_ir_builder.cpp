// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <microjit/ir/builder.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/verifier.hpp>

#include <reloco/default_allocator.hpp>
#include <reloco/string_view.hpp>

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

namespace {

using namespace microjit::ir;
using types = std::vector<type>;

class IrBuilder : public ::testing::Test {
protected:
  module m = module::try_create(reloco::default_allocator(), profiles::kernel_1).value();
  static constexpr region mem{0};
  static constexpr region rom{1};

  void SetUp() override {
    ASSERT_TRUE(m.try_add_region("mem").value() == mem);
    ASSERT_TRUE(m.try_add_region("rom", region_kind::read_only).value() == rom);
  }

  symbol add(reloco::string_view name, const types &parameters, const types &results,
             symbol_kind kind = symbol_kind::internal) {
    return m.try_add_function(name, parameters, results, kind).value();
  }
  /// Fills a new function (ptr, i1, i32) and expects @p message.
  template <class Fill> void refuses(const char *message, Fill fill) {
    const std::string name = "refused" + std::to_string(m.functions().size());
    const symbol self = add(name, {type::ptr, type::i1, type::i32}, {});
    builder build(m, self);
    fill(build);
    EXPECT_STREQ(wrong(build), message);
  }
  /// What is wrong with the function, or "".
  static const char *RELOCO_STATIC_STR wrong(builder &build) {
    const auto done = build.finish();
    return done ? "" : done.error().message;
  }
};

TEST_F(IrBuilder, StraightLine) {
  const symbol build_self = add("add3", {type::i32, type::i32, type::i32}, {type::i32});
  builder build(m, build_self);
  const value s = build.integer(int_op::add, build.parameter(0), build.parameter(1));
  const value t = build.integer(int_op::add, s, build.parameter(2));
  build.ret({t});
  EXPECT_STREQ(wrong(build), "");
  const function &f = m.functions()[0];
  EXPECT_EQ(f.instructions().size(), 3U);
  EXPECT_TRUE(m.name(m.symbols()[f.self().index]) == "add3");
  EXPECT_TRUE(m.find("add3").value() == f.self());
}

TEST_F(IrBuilder, ConstantsAreShared) {
  const symbol build_self = add("f", {}, {});
  builder build(m, build_self);
  const value a = build.constant(type::i8, 0x1FF);
  const value b = build.constant(type::i8, 0xFF);
  const value c = build.constant(type::i16, 0xFF);
  EXPECT_TRUE(a == b);
  EXPECT_TRUE(b != c);
}

// The loop of the design document, section 10, without its address checks.
TEST_F(IrBuilder, LoopWithExit) {
  const symbol build_self = add("loop", {type::ptr}, {type::i32});
  builder build(m, build_self);
  const types two{type::i32, type::i32};
  const block loop = build.add_block(block_kind::normal, two);
  const block leave = build.add_block(block_kind::exit, two);
  const address at{mem, build.parameter(0), 40, attribute::aligned | attribute::little};
  const value before = build.load(type::i32, at);
  const value hundred = build.constant(type::i32, 100);
  build.br(loop, {before, hundred});
  build.switch_to(loop);
  const value sum = build.parameter(loop, 0);
  const value left = build.parameter(loop, 1);
  const value zero = build.constant(type::i32, 0);
  const value more = build.icmp(int_cond::sgt, left, zero);
  build.guard(more, leave, {sum, left});
  const value next = build.integer(int_op::add, sum, left);
  const value one = build.constant(type::i32, 1);
  const value fewer = build.integer(int_op::sub, left, one);
  build.br(loop, {next, fewer});
  build.switch_to(leave);
  build.store(build.parameter(leave, 0), at);
  build.ret({build.parameter(leave, 1)});
  EXPECT_STREQ(wrong(build), "");
}

TEST_F(IrBuilder, SlowBlockAsksTheEngine) {
  const types in{type::ptr, type::i32};
  const types value_and_verdict{type::i32, type::i32};
  const symbol engine = m.try_add_external("engine_read", in, value_and_verdict).value();
  const symbol build_self = add("device", {type::ptr, type::i32}, {type::i32});
  builder build(m, build_self);
  const types word{type::i32};
  const block slow = build.add_block(block_kind::slow, word, word);
  const block stopped = build.add_block(block_kind::exit);
  const value size = build.constant(type::i32, 0x10000);
  const value ram = build.icmp(int_cond::ult, build.parameter(1), size);
  const value pointer = build.ptradd(build.parameter(0), build.parameter(1));
  const value loaded = build.load(type::i32, {mem, pointer, 0, attribute::little}, ram, slow, {build.parameter(1)});
  build.ret({loaded});
  build.switch_to(slow);
  const value got = build.call(engine, {build.parameter(0), build.parameter(slow, 0)});
  const value zero = build.constant(type::i32, 0);
  const value go_on = build.icmp(int_cond::eq, builder::result(got, 1), zero);
  build.guard(go_on, stopped, {});
  build.resume({got});
  build.switch_to(stopped);
  const value why = build.constant(type::i32, 3);
  build.ret({why});
  EXPECT_STREQ(wrong(build), "");
}

TEST_F(IrBuilder, RefusesParametersThatAreNotThere) {
  refuses("an operand is not a value of this function",
          [](builder &b) { static_cast<void>(b.unary(int_unary_op::neg, b.parameter(3))); });
}

TEST_F(IrBuilder, RefusesWrongTypes) {
  const symbol build_self = add("f", {type::i32, type::i64}, {});
  builder build(m, build_self);
  const value bad = build.integer(int_op::add, build.parameter(0), build.parameter(1));
  EXPECT_FALSE(bad.valid());
  build.ret(); // does nothing: the first problem stays
  EXPECT_STREQ(wrong(build), "an operand has the wrong type");
}

TEST_F(IrBuilder, RefusesFloatsInAKernel) {
  const types floats{type::f32};
  EXPECT_FALSE(m.try_add_function("f", floats, {}).has_value());
  const symbol build_self = add("g", {}, {});
  builder build(m, build_self);
  static_cast<void>(build.constant(type::f64, 0));
  EXPECT_STREQ(wrong(build), "the type is not in the module's profile");
}

TEST_F(IrBuilder, Switch) {
  const symbol self = add("choose", {type::i32}, {type::i64});
  builder build(m, self);
  const types one{type::i64};
  const block end = build.add_block(block_kind::normal, one);
  const value first = build.constant(type::i64, 1);
  build.begin_switch(build.parameter(0), end, {first});
  const value second = build.constant(type::i64, 2); // also while the cases are added
  build.add_case(3, end, {second});
  const value third = build.constant(type::i64, 3);
  build.add_case(0xFFFFFFFFU, end, {third});
  build.end_switch();
  build.switch_to(end);
  build.ret({build.parameter(end, 0)});
  EXPECT_STREQ(wrong(build), "");
  const function &f = m.functions()[0];
  EXPECT_EQ(f.instructions()[0].result_count, 0U);
  EXPECT_EQ(f.operands(f.instructions()[0]).size(), 14U);
}

TEST_F(IrBuilder, RefusesWrongSwitches) {
  const auto of = [&](type t, std::vector<std::uint64_t> cases) {
    return [&, t, cases](builder &b) {
      const block to = b.add_block();
      const value v = b.constant(t, 0);
      b.begin_switch(v, to);
      for (const std::uint64_t each : cases) {
        b.add_case(each, to);
      }
      b.end_switch();
      b.switch_to(to);
      b.ret();
    };
  };
  refuses("", of(type::i8, {0, 255}));
  refuses("", of(type::i1, {}));
  refuses("the cases of a switch must ascend, as unsigned numbers", of(type::i32, {5, 5}));
  refuses("the cases of a switch must ascend, as unsigned numbers", of(type::i64, {~std::uint64_t{0}, 0}));
  refuses("a case does not fit the type of the switch", of(type::i8, {256}));
  refuses("the operation is for integers", of(type::ptr, {0}));
  refuses("a case needs a switch", [](builder &b) { b.add_case(0, block{0}); });
  refuses("there is no switch to end", [](builder &b) { b.end_switch(); });
  refuses("the entry block cannot be a target", [](builder &b) {
    b.begin_switch(b.parameter(2), block{0});
    b.end_switch();
  });
  const auto starts = [](builder &b) {
    const block to = b.add_block();
    b.switch_to(to);
    b.ret();
    b.switch_to(block{0});
    b.begin_switch(b.parameter(2), to);
  };
  refuses("a switch has not been ended", starts);
  refuses("a switch has not been ended", [&](builder &b) {
    starts(b);
    b.ret();
  });
  refuses("an exit or slow block does not branch", [](builder &b) {
    const block out = b.add_block(block_kind::exit);
    b.guard(b.parameter(1), out, {});
    b.ret();
    b.switch_to(out);
    b.begin_switch(b.parameter(2), out);
    b.end_switch();
  });
}

TEST_F(IrBuilder, IndirectCalls) {
  const types pair{type::ptr, type::i32};
  const types word{type::i32};
  const symbol like = add("like", pair, word);
  const symbol other = add("other", pair, {});
  const symbol outside = add("outside", {}, {}, symbol_kind::host);
  const symbol self = add("caller", pair, word);
  builder build(m, self);
  const value at = build.parameter(0);
  const value got = build.call_indirect(like, at, {at, build.parameter(1)});
  build.tail_call_indirect(like, at, {at, got});
  EXPECT_STREQ(wrong(build), "");
  const function &f = m.functions()[m.symbols()[self.index].body];
  EXPECT_EQ(argument_count(f.instructions()[0]), 2U);
  EXPECT_EQ(f.operands(f.instructions()[0])[3], at.index); // the address is behind the arguments

  const value number = value{};
  refuses("an operand is not a value of this function", [&](builder &b) {
    b.call_indirect(other, number, {b.parameter(0), b.parameter(2)});
    b.ret();
  });
  refuses("an operand has the wrong type", [&](builder &b) {
    b.call_indirect(other, b.parameter(2), {b.parameter(0), b.parameter(2)});
    b.ret();
  });
  refuses("the number of values does not match", [&](builder &b) {
    b.call_indirect(other, b.parameter(0), {b.parameter(0)});
    b.ret();
  });
  refuses("generated code cannot call a host function", [&](builder &b) {
    b.call_indirect(outside, b.parameter(0), {});
    b.ret();
  });
  refuses("a call needs a function of this module",
          [](builder &b) { b.call_indirect(symbol{99}, b.parameter(0), {}); });
  refuses("a call needs a function of this module",
          [](builder &b) { b.tail_call_indirect(symbol{99}, b.parameter(0), {}); });
  refuses("a tail call needs a function with the same results",
          [&](builder &b) { b.tail_call_indirect(like, b.parameter(0), {b.parameter(0), b.parameter(2)}); });
}

TEST_F(IrBuilder, StackSlots) {
  const auto slot = [](std::uint32_t size, std::uint32_t alignment) {
    return [size, alignment](builder &b) {
      static_cast<void>(b.stack_slot(size, alignment));
      b.ret();
    };
  };
  refuses("", slot(1, 1));
  refuses("", slot(most_slot_size, 16));
  refuses("the size of a stack slot is from 1 to 1048576", slot(0, 1));
  refuses("the size of a stack slot is from 1 to 1048576", slot(most_slot_size + 1U, 1));
  for (const std::uint32_t alignment : {0U, 3U, 24U, 32U}) {
    refuses("the alignment of a stack slot is 1, 2, 4, 8 or 16", slot(8, alignment));
  }
  refuses("a stack slot belongs in the entry block", [](builder &b) {
    const block next = b.add_block();
    b.br(next);
    b.switch_to(next);
    static_cast<void>(b.stack_slot(8, 8));
    b.ret();
  });
  refuses("the operation is for integers", [](builder &b) {
    static_cast<void>(b.ptrtoint(type::ptr, b.parameter(0)));
    b.ret();
  });
  refuses("the operation is for integers", [](builder &b) {
    static_cast<void>(b.inttoptr(b.parameter(0)));
    b.ret();
  });
  refuses("an operand has the wrong type", [](builder &b) {
    static_cast<void>(b.ptrtoint(type::i32, b.parameter(2)));
    b.ret();
  });
}

TEST_F(IrBuilder, Links) {
  const types word{type::i32};
  const symbol resolver = add("resolver", word, word);
  const symbol outside = add("outside", word, word, symbol_kind::host);
  const symbol link = m.try_add_link("link", resolver).value();
  EXPECT_EQ(m.symbols()[link.index].shape.parameter_count, 1U);
  EXPECT_FALSE(m.try_add_link("link", resolver).has_value()); // the name is taken
  EXPECT_FALSE(m.try_add_link("second", link).has_value());
  EXPECT_FALSE(m.try_add_link("second", outside).has_value());
  EXPECT_FALSE(m.try_add_link("second", symbol{99}).has_value());
  EXPECT_FALSE(m.try_add_function("third", word, word, symbol_kind::link).has_value());

  const symbol self = add("caller", word, word);
  builder build(m, self);
  const value got = build.call(link, {build.parameter(0)});
  build.tail_call(link, {got});
  EXPECT_STREQ(wrong(build), "");
  builder none(m, link);
  EXPECT_STREQ(wrong(none), "a builder needs a function of the module");
  builder from_outside(m, outside);
  from_outside.tail_call(link, {from_outside.parameter(0)});
  EXPECT_STREQ(wrong(from_outside), "a tail call is between internal functions");
}

TEST_F(IrBuilder, RefusesMistakes) {
  const symbol host = add("host", {}, {}, symbol_kind::host);
  const types word{type::i32};
  refuses("the block has no terminator", [](builder &) {});
  refuses("the block has ended already", [](builder &b) {
    b.ret();
    b.ret();
  });
  refuses("the number of values does not match", [](builder &b) { b.ret({b.parameter(2)}); });
  refuses("a store into a region that is read-only",
          [&](builder &b) { b.store(b.parameter(2), {rom, b.parameter(0), 0, {}}); });
  refuses("i1 cannot be loaded or stored",
          [&](builder &b) { static_cast<void>(b.load(type::i1, {mem, b.parameter(0), 0, {}})); });
  refuses("an access has one byte order",
          [&](builder &b) { b.store(b.parameter(2), {mem, b.parameter(0), 0, attribute::little | attribute::big}); });
  refuses("the entry block cannot be a target", [](builder &b) { b.br(block{0}); });
  refuses("a guard needs an exit block", [](builder &b) {
    const block to = b.add_block();
    b.guard(b.parameter(1), to, {});
  });
  refuses("a block is given the wrong number of arguments", [&](builder &b) {
    const block to = b.add_block(block_kind::normal, word);
    b.br(to);
  });
  refuses("a slow block is not entered by a branch or guard", [](builder &b) {
    const block to = b.add_block(block_kind::slow);
    b.br(to);
  });
  refuses("resume belongs in a slow block", [](builder &b) { b.resume(); });
  refuses("trunc needs a narrower type", [](builder &b) { static_cast<void>(b.trunc(type::i64, b.parameter(2))); });
  refuses("an operand is not a value of this function", [](builder &b) { b.guard(value{12345}, block{0}, {}); });
  refuses("generated code cannot call a host function", [&](builder &b) { b.call(host, {}); });
}

TEST_F(IrBuilder, DefinitionsMustDominateUses) {
  const symbol build_self = add("diamond", {type::i1, type::i32}, {type::i32});
  builder build(m, build_self);
  const block left = build.add_block();
  const block right = build.add_block();
  const block join = build.add_block();
  build.br_if(build.parameter(0), left, {}, right, {});
  build.switch_to(left);
  const value only_left = build.unary(int_unary_op::neg, build.parameter(1));
  build.br(join);
  build.switch_to(right);
  build.br(join);
  build.switch_to(join);
  build.ret({only_left});
  EXPECT_STREQ(wrong(build), "a value is used where it may not have been defined");
}

TEST_F(IrBuilder, ExitBlocksSeeOnlyWhatTheyAreGiven) {
  const symbol build_self = add("f", {type::i1, type::i32}, {type::i32});
  builder build(m, build_self);
  const block leave = build.add_block(block_kind::exit);
  const value inner = build.unary(int_unary_op::neg, build.parameter(1));
  build.guard(build.parameter(0), leave, {});
  build.ret({inner});
  build.switch_to(leave);
  build.ret({inner});
  EXPECT_STREQ(wrong(build), "an exit or slow block uses a value that was not passed to it");
}

// Two entries into one loop: recompiled code does this. The value from the entry reaches everything.
TEST_F(IrBuilder, IrreducibleFlow) {
  const symbol build_self = add("f", {type::i1, type::i32}, {type::i32});
  builder build(m, build_self);
  const block a = build.add_block();
  const block b = build.add_block();
  const block out = build.add_block();
  const value before = build.unary(int_unary_op::neg, build.parameter(1));
  build.br_if(build.parameter(0), a, {}, b, {});
  build.switch_to(a);
  build.br_if(build.parameter(0), b, {}, out, {});
  build.switch_to(b);
  const value in_b = build.unary(int_unary_op::not_, before);
  build.br_if(build.parameter(0), a, {}, out, {});
  build.switch_to(out);
  build.ret({before});
  EXPECT_STREQ(wrong(build), "");

  const symbol again_self = add("g", {type::i1, type::i32}, {type::i32});
  builder again(m, again_self);
  const block c = again.add_block();
  const block d = again.add_block();
  again.br_if(again.parameter(0), c, {}, d, {});
  again.switch_to(c);
  const value in_c = again.unary(int_unary_op::neg, again.parameter(1));
  again.br(d);
  again.switch_to(d);
  again.br_if(again.parameter(0), c, {}, d, {});
  static_cast<void>(in_b);
  static_cast<void>(in_c);
  EXPECT_STREQ(wrong(again), "");
}

// Nothing recurses, so this must not need a deep stack.
TEST_F(IrBuilder, LongChainOfBlocks) {
  const symbol build_self = add("chain", {type::i32}, {type::i32});
  builder build(m, build_self);
  const value first = build.unary(int_unary_op::neg, build.parameter(0));
  for (int i = 0; i < 2000; ++i) {
    const block next = build.add_block();
    build.br(next);
    build.switch_to(next);
  }
  build.ret({first});
  EXPECT_STREQ(wrong(build), "");
}

TEST_F(IrBuilder, StopsAtTheLimit) {
  limits few;
  few.instructions = 4;
  module small = module::try_create(reloco::default_allocator(), profiles::kernel_1, {}, few).value();
  const symbol self = small.try_add_function("f", {}, {}).value();
  builder build(small, self);
  for (int i = 0; i < 10; ++i) {
    build.source(1);
  }
  EXPECT_STREQ(wrong(build), "the function is too large");
}

TEST_F(IrBuilder, NamesAreUnique) {
  add("twice", {}, {});
  EXPECT_FALSE(m.try_add_function("twice", {}, {}).has_value());
  EXPECT_EQ(m.functions().size(), 1U);
  EXPECT_FALSE(m.try_add_region("mem").has_value());
}

} // namespace
