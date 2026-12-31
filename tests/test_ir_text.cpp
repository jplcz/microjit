// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <microjit/ir/builder.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/text.hpp>

#include <microfmt/sinks/memory_buffer.hpp>
#include <reloco/default_allocator.hpp>
#include <reloco/string_view.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace microjit::ir;

std::string printed(const module &m) {
  std::string text;
  microfmt::memory_buffer<256> out;
  EXPECT_TRUE(try_print(out.as_sink(), m, reloco::default_allocator()).has_value());
  for (const char c : out.view()) {
    text.push_back(c);
  }
  return text;
}

std::string message(const text_error &e) {
  std::string text;
  microfmt::memory_buffer<256> out;
  microfmt::format_to(out.as_sink(), "{}", e);
  for (const char c : out.view()) {
    text.push_back(c);
  }
  return text;
}

/// Parses, prints, and parses that again: the second print must be the same as the first, which is returned.
std::string round_trip(const std::string &text) {
  const auto first = parse(text, reloco::default_allocator());
  if (!first) {
    return message(first.error());
  }
  std::string once = printed(first.value());
  const auto second = parse(once, reloco::default_allocator());
  EXPECT_TRUE(second.has_value()) << once << message(second.error());
  if (second) {
    EXPECT_EQ(printed(second.value()), once);
  }
  return once;
}

/// The error of a function with this body and parameters %p: ptr, %c: i1, %n: i32.
std::string refused(const std::string &body) {
  const std::string text =
      "profile kernel.1\nregion @mem\nfunc @f(%p: ptr, %c: i1, %n: i32) -> i32 {\n^entry:\n" + body + "\n}";
  const auto m = parse(text, reloco::default_allocator());
  return m ? "accepted" : message(m.error());
}

std::string everything() {
  return R"(
profile application.1 + vector     ; all operations that there are
region @mem
region @rom readonly
region @own private
region @own private
external @helper(i32, ptr) -> (i32, i1) reads(@mem, @rom) writes(@mem)
external @sqrt(i64) -> i64 pure
external @unknown()
link @next = @work

func host @enter(%p: ptr) -> i32 {
^entry:
  %r = call @work(%p, 7)
  ret %r
}

func @work(%p: ptr, %n: i32) -> i32 {
^start:
  src 0x10000040
  %slot = stack_slot 24, align 8
  %big = stack_slot 0x10000, align 16
  %address = ptrtoint.i64 %slot
  %back = inttoptr %address
  %fixed = inttoptr i32 0x40000000
  %low = ptrtoint.i8 %big
  %a = add.i32 %n, -1
  %b = clz.i32 %a
  %c = icmp.slt.i32 %a, %b
  %d, %o = smul_overflow.i32 %a, 100000
  %e, %k = add_carry.i32 %d, %a, %c
  %f, %l = sub_borrow.i32 %e, 5, 1
  %w = sext.i64 %f
  %z = zext.i64 i8 255
  %q = select.i64 %l, %w, %z
  %t = trunc.i32 %q
  %x = ptradd %p, %t
  %y = ptradd_s %x, i32 -4
  %v = load.i32 @mem, %y + -8, aligned, le, volatile
  %u = load.i32 @rom, %y, be, when %o, else ^slow(%v)
  store.i32 @mem, %u, %y + 16, when %k, else ^other
  %g = detour.i32 %c, %u, ^slow(3)
  %at = atomic_load.i32 @mem, %p, acquire
  %at2 = atomic_load.ptr @mem, %p + 8, relaxed
  %at3 = atomic_load.i32 @mem, %p + -4, seq_cst, when %k, else ^slow(%at)
  atomic_store.i8 @mem, 1, %p, release
  atomic_store.i32 @mem, %at3, %p + 4, seq_cst, when %k, else ^other
  %old = atomic_rmw.add.i64 @mem, %w, %p, acq_rel
  %old2 = atomic_rmw.smax.i16 @mem, -5, %p + 2, relaxed
  %old3 = atomic_rmw.xchg.i32 @mem, %at, %p, seq_cst, when %k, else ^slow(1)
  %old4 = atomic_rmw.xchg.ptr @mem, %at2, %p, seq_cst
  %was, %done = atomic_cmpxchg.i32 @mem, %at, 5, %p, acq_rel
  %was2, %done2 = atomic_cmpxchg.i32 @mem, 0, %was, %p + 64, release, when %done, else ^asked(%at3)
  fence acquire
  fence release
  fence acq_rel
  fence seq_cst
  %h, %i = call @helper(%g, %p)
  call @unknown()
  %h2, %i2 = call_indirect @helper, %y(%h, %p)
  call_indirect @unknown, 4096()
  guard %i, ^out(%h)
  br_if %i, ^loop(%h), ^dead_end
^loop(%m: i32):
  %m2 = sub.i32 %m, 1
  %more = icmp.ne.i32 %m2, 0
  br_if %more, ^loop(%m2), ^last
^last:
  %first = call @next(%p, 1)
  tail_call @next(%p, %m2)
^dead_end:
  switch.i32 %n, [0: ^only, 7: ^loop(%h), 0x100000: ^only, -1: ^loop(5)], ^only
^only:
  switch.i64 %w, [], ^end
^end:
  br_if %i, ^end2, ^end3
^end2:
  tail_call_indirect @work, %p(%x, %n)
^end3:
  trap
slow ^slow(%s: i32) -> i32:
  resume %s
slow ^asked(%s3: i32) -> (i32, i1):
  resume %s3, 1
slow ^other:
  resume
exit ^out(%s2: i32):
  ret %s2
}
)";
}

class IrText : public ::testing::Test {};

TEST_F(IrText, RoundTripOfEverything) {
  const std::string text = round_trip(everything());
  for (const std::string &part :
       std::vector<std::string>{"profile application.1 + vector\n", "region @rom readonly\n",
                                "external @helper(i32, ptr) -> (i32, i1) reads(@mem, @rom) writes(@mem)\n",
                                "external @sqrt(i64) -> i64 pure\n", "external @unknown()\n",
                                "func host @enter(%0: ptr) -> i32 {\n", "zext.i64 i8 255", "smul_overflow.i32",
                                "+ -8, aligned, le, volatile\n", ", be, when %", " = icmp.slt.i32 %"}) {
    EXPECT_NE(text.find(part), std::string::npos) << part << "\n" << text;
  }
}

TEST_F(IrText, PrintsWhatTheBuilderMakes) {
  module m = module::try_create(reloco::default_allocator(), profiles::embedded_1).value();
  const std::vector<type> two{type::i32, type::i32};
  const std::vector<type> one{type::i32};
  const symbol self = m.try_add_function("sum", two, one, symbol_kind::host).value();
  builder build(m, self);
  const value a = build.integer(int_op::add, build.parameter(0), build.parameter(1));
  const value big = build.constant(type::i32, 0xF0000004U);
  const value b = build.integer(int_op::xor_, a, big);
  build.ret({b});
  ASSERT_TRUE(build.finish().has_value());
  EXPECT_EQ(printed(m), "profile embedded.1\n\n\n"
                        "func host @sum(%0: i32, %1: i32) -> i32 {\n"
                        "^0:\n"
                        "  %2 = add.i32 %0, %1\n"
                        "  %3 = xor.i32 %2, 0xf0000004\n"
                        "  ret %3\n"
                        "}\n");
}

// The examples in the design document are complete modules, and stay correct because of this.
TEST_F(IrText, ExamplesOfTheDocument) {
  std::ifstream file(MICROJIT_TEST_DOCUMENT);
  std::stringstream all;
  all << file.rdbuf();
  const std::string document = all.str();
  int found = 0;
  const std::string open = "```\nprofile ";
  for (std::size_t at = document.find(open); at != std::string::npos; at = document.find(open, at + 1U)) {
    const std::size_t end = document.find("\n```", at + 4U);
    const std::string printed_text = round_trip(document.substr(at + 4U, end - at - 4U));
    EXPECT_EQ(printed_text.rfind("profile ", 0), 0U) << printed_text;
    ++found;
  }
  EXPECT_EQ(found, 2);
}

TEST_F(IrText, TextAndBuilderInOneModule) {
  module m = module::try_create(reloco::default_allocator(), profiles::kernel_1).value();
  const std::vector<type> one{type::i32};
  ASSERT_TRUE(m.try_add_region("mem").has_value());
  ASSERT_TRUE(m.try_add_external("helper", one, one).has_value());
  const auto added = parse_into(m, "region @mem func @f(%a: i32) -> i32 { ^e: %b = call @helper(%a) ret %b }");
  ASSERT_TRUE(added.has_value()) << message(added.error());
  EXPECT_TRUE(m.find("f").has_value());
  EXPECT_FALSE(parse_into(m, "region @mem readonly").has_value());
  EXPECT_FALSE(parse_into(m, "profile application.1").has_value());
}

TEST_F(IrText, SaysWhereAMistakeIs) {
  EXPECT_EQ(refused("  %x = ad.i32 %n, 1"), "5:8: unknown operation, or not with this type");
  EXPECT_EQ(refused("  %x = add.i32 %m, 1"), "5:16: the value has not been defined before");
  EXPECT_EQ(refused("  %x = add.i32 %c, 1"), "5:16: the value has another type");
  EXPECT_EQ(refused("  %x = add.i8 1, 256"), "5:18: the number does not fit");
  EXPECT_EQ(refused("  %x = add.i8 1, -129"), "5:18: the number does not fit");
  EXPECT_EQ(refused("  %n = add.i32 1, 1"), "5:3: the name is taken");
  EXPECT_EQ(refused("  %x, %y = add.i32 1, 1"), "5:3: the operation has another number of results");
  EXPECT_EQ(refused("  br ^nowhere"), "5:6: unknown block");
  EXPECT_EQ(refused("  br ^entry"), "5:6: the entry block cannot be a target");
  EXPECT_EQ(refused("  ret 1\n  ret 1"), "6:3: the block has ended already");
  EXPECT_EQ(refused("  %x = load.i32 @rom, %p"), "5:17: unknown region");
  EXPECT_EQ(refused("  %x = add.f32 1, 1").substr(0, 2), "5:");
  EXPECT_EQ(refused("  src 1"), "4:1: the block has no terminator");
  EXPECT_EQ(refused("  br ^b\n^a:\n  %x = neg.i32 %n\n  ret %x\n^b:\n  ret %x"),
            "10:3: a value is used where it may not have been defined");
  EXPECT_EQ(refused("  switch.i8 1, [256: ^b], ^b\n^b:\n ret 1"), "5:17: the number does not fit");
  EXPECT_EQ(refused("  switch.i8 1, [1 ^b], ^b\n^b:\n ret 1"), "5:19: expected ':'");
  EXPECT_EQ(refused("  switch.i8 1, [1: ^b 2: ^b], ^b\n^b:\n ret 1"), "5:23: expected ','");
  EXPECT_EQ(refused("  switch.i8 1, ^b\n^b:\n ret 1"), "5:16: expected '['");
  EXPECT_EQ(refused("  switch.i8 1, [2: ^b, 1: ^b], ^b\n^b:\n ret 1"),
            "5:3: the cases of a switch must ascend, as unsigned numbers");
  EXPECT_EQ(refused("  %x = call_indirect @f, %n(%p, %c, %n)\n  ret 1").substr(0, 2), "5:");
  EXPECT_EQ(refused("  %x = call_indirect @f(%p, %c, %n)\n  ret 1"), "5:24: expected ','");
  EXPECT_EQ(refused("  %x = call_indirect @g, %p()\n  ret 1"), "5:22: unknown function");
  EXPECT_EQ(refused("  tail_call_indirect @f, %p(%p, %c, %n)"), "accepted");
  EXPECT_EQ(refused("  %x = stack_slot 8\n  ret 1"), "6:3: expected ','");
  EXPECT_EQ(refused("  %x = stack_slot 8, 8\n  ret 1"), "5:22: expected align");
  EXPECT_EQ(refused("  %x = stack_slot 8, align 3\n  ret 1"), "5:3: the alignment of a stack slot is 1, 2, 4, 8 or 16");
  EXPECT_EQ(refused("  ret 1").substr(0, 8), "accepted");
}

TEST_F(IrText, RefusesBadModules) {
  const auto says = [](reloco::string_view text) {
    const auto m = parse(text, reloco::default_allocator());
    return m ? std::string("accepted") : message(m.error());
  };
  EXPECT_EQ(says(""), "1:1: a text starts with its profile");
  EXPECT_EQ(says("profile desktop.1"), "1:9: unknown profile");
  EXPECT_EQ(says("profile kernel.1 + float"), "1:20: the profile does not have this group");
  EXPECT_EQ(says("profile kernel.1 func @f("), "1:26: expected the name of a parameter");
  EXPECT_EQ(says("profile kernel.1 func @f() {"), "1:29: expected '}'");
  EXPECT_EQ(says("profile kernel.1 func @f() { }"), "1:30: expected a block");
  EXPECT_EQ(says("profile kernel.1 external @f() external @f()"), "1:41: the name is taken");
  EXPECT_EQ(says("profile kernel.1 region @"), "1:25: expected the name of a region");
  EXPECT_EQ(says("profile kernel.1 link @a = @b"), "1:28: a link needs an internal function");
  EXPECT_EQ(says("profile kernel.1 external @b() link @a = @b"), "1:42: a link needs an internal function");
  EXPECT_EQ(says("profile kernel.1 link @a = @a"), "1:28: a link needs an internal function");
  EXPECT_EQ(says("profile kernel.1 link @a @b"), "1:26: expected '='");
  EXPECT_EQ(says("profile kernel.1 func @b() { ^e: ret } link @b = @b"), "1:45: the name is taken");
  EXPECT_EQ(says("profile kernel.1"), "accepted");
}

// Dead code is kept, in an order that does not change any more.
TEST_F(IrText, DeadBlocks) {
  const std::string text = round_trip(R"(profile kernel.1
func @f(%a: i32) -> i32 {
^e: br ^live
^d1: %x = neg.i32 %a  br ^d2
^d2: %y = neg.i32 %x  %c = icmp.eq.i32 %y, 0  br_if %c, ^d1, ^live
^d3: br ^d2
^live: ret %a
})");
  EXPECT_EQ(text.find("profile"), std::string::npos) << "%x does not reach ^d2 through ^d3";
  const std::string good = round_trip(R"(profile kernel.1
func @f(%a: i32) -> i32 {
^e: %z = not.i32 %a br ^live
^d1: %x = neg.i32 %z  br ^d2(%x)
^d2(%w: i32): %y = neg.i32 %w  %c = icmp.eq.i32 %y, 0  br_if %c, ^d1, ^live
^d3: br ^d2(1)
^live: ret %z
})");
  EXPECT_EQ(good.rfind("profile", 0), 0U) << good;
}

// Changes texts at random. Whatever comes out must be refused with a position, or survive a round trip.
TEST_F(IrText, RandomChanges) {
  std::mt19937 random(3);
  const std::string original = everything();
  std::vector<std::string> words;
  std::istringstream split(original);
  for (std::string word; split >> word;) {
    words.push_back(word);
  }
  int accepted = 0;
  for (int i = 0; i < 6000 && !HasFailure(); ++i) {
    std::vector<std::string> changed = words;
    for (std::size_t n = 1U + random() % 2U; n > 0U; --n) {
      const std::size_t at = random() % changed.size();
      switch (random() % 4U) {
      case 0:
        changed.at(at).clear();
        break;
      case 1:
        changed.at(at) = words.at(random() % words.size());
        break;
      case 2:
        changed.at(at) += " " + words.at(random() % words.size());
        break;
      default:
        if (!changed.at(at).empty()) {
          changed.at(at).at(random() % changed.at(at).size()) = static_cast<char>(32U + random() % 95U);
        }
        break;
      }
    }
    std::string text;
    for (const std::string &word : changed) {
      text += word + (word == "are" ? "\n" : " ");
    }
    accepted += round_trip(text).rfind("profile ", 0) == 0U ? 1 : 0;
  }
  EXPECT_GT(accepted, 100);
}

TEST_F(IrText, RefusesBadAtomics) {
  EXPECT_EQ(refused("  %x = atomic_load.i32 @mem, %p, release\n  ret %x"),
            "5:3: a load is relaxed, acquire or seq_cst");
  EXPECT_EQ(refused("  %x = atomic_load.i32 @mem, %p, acq_rel\n  ret %x"),
            "5:3: a load is relaxed, acquire or seq_cst");
  EXPECT_EQ(refused("  atomic_store.i32 @mem, %n, %p, acquire\n  ret 1"),
            "5:3: a store is relaxed, release or seq_cst");
  EXPECT_EQ(refused("  fence relaxed\n  ret 1"), "5:3: a relaxed fence does nothing");
  EXPECT_EQ(refused("  %x = atomic_load.i1 @mem, %p, relaxed\n  ret 1"),
            "5:3: an atomic access is of an integer or pointer");
  EXPECT_EQ(refused("  %x = atomic_rmw.add.ptr @mem, %p, %p, relaxed\n  ret 1"),
            "5:3: a pointer can only be exchanged");
  EXPECT_EQ(refused("  %x = atomic_load.i64 @mem, %p, relaxed\n  ret 1"),
            "5:3: atomics on i64 are not in the module's profile");
  EXPECT_EQ(refused("  %x = atomic_load.i32 @mem, %p\n  ret 1"), "6:3: expected ','");
  EXPECT_EQ(refused("  %x = atomic_load.i32 @mem, %p, strong\n  ret 1"),
            "5:34: expected relaxed, acquire, release, acq_rel or seq_cst");
  EXPECT_EQ(refused("  %x = atomic_rmw.nand.i32 @mem, %n, %p, relaxed\n  ret 1"),
            "5:8: unknown operation, or not with this type");
  EXPECT_EQ(refused("  %x = atomic_cmpxchg.i32 @mem, 1, 2, %p, relaxed\n  ret 1"),
            "5:3: the operation has another number of results");
  EXPECT_EQ(refused("  %x, %y = atomic_cmpxchg.i32 @mem, 1, 2, %p, relaxed, when %c, else ^s\n  ret 1\nslow ^s -> "
                    "i32:\n resume 1"),
            "5:3: the slow block has other results");
  EXPECT_EQ(refused("  ret 1\nslow ^s() -> (i32, i1, i1):\n resume 1, 1, 1"),
            "6:1: only a slow block has results, at most two");
  const auto m = parse("profile embedded.1 region @m func @f(%p: ptr) { ^e: atomic_store.i8 @m, 1, %p, relaxed ret }",
                       reloco::default_allocator());
  EXPECT_FALSE(m.has_value());
  const auto fence = parse("profile embedded.1 func @f() { ^e: fence seq_cst ret }", reloco::default_allocator());
  EXPECT_FALSE(fence.has_value());
  const auto more = parse("profile embedded.1 + atomic region @m func @f(%p: ptr) { ^e: atomic_store.i8 @m, 1, %p, "
                          "relaxed fence seq_cst ret }",
                          reloco::default_allocator());
  EXPECT_TRUE(more.has_value());
}

} // namespace
