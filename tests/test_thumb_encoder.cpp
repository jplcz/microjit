// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <microjit/arch/thumb/encoder.hpp>

#include <reloco/default_allocator.hpp>
#include <reloco/error.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace {

using namespace microjit::arch::thumb;

encoder fresh() { return encoder(reloco::default_allocator()); }

std::string hex(const encoder &e) {
  const std::string digits = "0123456789abcdef";
  std::string text;
  for (const std::uint8_t byte : e.code()) {
    text.push_back(digits.at(byte >> 4U));
    text.push_back(digits.at(byte & 15U));
  }
  return text;
}

template <class Emit> void check(Emit emit, const std::string &bytes, const std::string &text) {
  encoder e = fresh();
  emit(e);
  EXPECT_EQ(hex(e), bytes) << text;
}

void fill(encoder &e, std::size_t bytes) {
  for (std::size_t i = 0; i < bytes; i += 2U) {
    e.trap();
  }
}

class ThumbEncoder : public ::testing::Test {};

// The expected bytes are those of LLVM's assembler.
TEST_F(ThumbEncoder, Instructions) {
  check([](encoder &e) { e.move(reg::r0, reg::r9); }, "4846", "mov r0, r9");
  check([](encoder &e) { e.move_immediate(reg::r3, 200, flags::any); }, "c823", "movs r3, #200");
  check([](encoder &e) { e.move_immediate(reg::r3, 200, flags::keep); }, "4ff0c803", "mov.w r3, #200");
  check([](encoder &e) { e.move_immediate(reg::r8, 0xAB00AB00U, flags::keep); }, "4ff0ab28", "mov.w r8, #2868947712");
  check([](encoder &e) { e.move_immediate(reg::r1, 0xFFFFFF00U, flags::any); }, "6ff0ff01", "mvn r1, #255");
  check([](encoder &e) { e.move_immediate(reg::r1, 0x1234, flags::any); }, "41f23421", "movw r1, #4660");
  check([](encoder &e) { e.move_immediate(reg::r9, 0x12345678, flags::any); }, "45f27869c1f23429",
        "movw r9, #22136; movt r9, #4660");
  check([](encoder &e) { e.invert(flags::any, reg::r2, shifted{reg::r3}); }, "da43", "mvns r2, r3");
  check([](encoder &e) { e.alu(alu_op::add, flags::any, reg::r0, reg::r1, reg::r2); }, "8818", "adds r0, r1, r2");
  check([](encoder &e) { e.alu(alu_op::add, flags::keep, reg::r0, reg::r1, reg::r2); }, "01eb0200", "add.w r0, r1, r2");
  check([](encoder &e) { e.alu(alu_op::add, flags::keep, reg::r0, reg::r9, reg::r0); }, "4844", "add r0, r9");
  check([](encoder &e) { e.alu(alu_op::add, flags::set, reg::r8, reg::r9, reg::r10); }, "19eb0a08",
        "adds.w r8, r9, r10");
  check([](encoder &e) { e.alu(alu_op::sub, flags::any, reg::r0, reg::r1, shifted{reg::r2, shift_op::lsr, 7}); },
        "a1ebd210", "sub.w r0, r1, r2, lsr #7");
  check([](encoder &e) { e.alu(alu_op::rsb, flags::any, reg::r0, reg::r1, reg::r2); }, "501a", "subs r0, r2, r1");
  check([](encoder &e) { e.alu(alu_op::rsb, flags::any, reg::r0, reg::r1, 0); }, "4842", "rsbs r0, r1, #0");
  check([](encoder &e) { e.alu(alu_op::adc, flags::set, reg::r4, reg::r5, reg::r4); }, "6c41", "adcs r4, r5");
  check([](encoder &e) { e.alu(alu_op::sbc, flags::set, reg::r4, reg::r5, reg::r4); }, "75eb0404", "sbcs.w r4, r5, r4");
  check([](encoder &e) { e.alu(alu_op::and_, flags::any, reg::r1, reg::r1, 0xFF00FF00U); }, "01f0ff21",
        "and r1, r1, #4278255360");
  check([](encoder &e) { e.alu(alu_op::orn, flags::keep, reg::r1, reg::r2, reg::r3); }, "62ea0301", "orn r1, r2, r3");
  check([](encoder &e) { e.alu(alu_op::bic, flags::any, reg::r1, reg::r1, reg::r3); }, "9943", "bics r1, r3");
  check([](encoder &e) { e.alu(alu_op::eor, flags::any, reg::r1, reg::r8, reg::r1); }, "88ea0101", "eor.w r1, r8, r1");
  check([](encoder &e) { e.alu(alu_op::add, flags::any, reg::r1, reg::r2, 7); }, "d11d", "adds r1, r2, #7");
  check([](encoder &e) { e.alu(alu_op::add, flags::any, reg::r1, reg::r1, 255); }, "ff31", "adds r1, #255");
  check([](encoder &e) { e.alu(alu_op::add, flags::any, reg::r1, reg::r1, 0xFFFFFFFFU); }, "491e", "subs r1, r1, #1");
  check([](encoder &e) { e.alu(alu_op::sub, flags::keep, reg::r1, reg::r2, 0xFFFFF001U); }, "02f6ff71",
        "addw r1, r2, #4095");
  check([](encoder &e) { e.alu(alu_op::add, flags::keep, reg::r1, reg::r2, 0x1000000U); }, "02f18071",
        "add.w r1, r2, #16777216");
  check([](encoder &e) { e.alu(alu_op::sub, flags::keep, reg::sp, reg::sp, 64); }, "90b0", "sub sp, #64");
  check([](encoder &e) { e.alu(alu_op::sub, flags::keep, reg::sp, reg::sp, 1024); }, "adf5806d", "sub.w sp, sp, #1024");
  check([](encoder &e) { e.alu(alu_op::add, flags::keep, reg::r2, reg::sp, 1020); }, "ffaa", "add r2, sp, #1020");
  check([](encoder &e) { e.compare(reg::r0, reg::r1); }, "8842", "cmp r0, r1");
  check([](encoder &e) { e.compare(reg::r8, reg::r1); }, "8845", "cmp r8, r1");
  check([](encoder &e) { e.compare(reg::r0, shifted{reg::r1, shift_op::asr, 31}); }, "b0ebe17f",
        "cmp.w r0, r1, asr #31");
  check([](encoder &e) { e.compare(reg::r0, 255); }, "ff28", "cmp r0, #255");
  check([](encoder &e) { e.compare(reg::r8, 1); }, "b8f1010f", "cmp.w r8, #1");
  check([](encoder &e) { e.compare(reg::r0, 0xFFFFFFFEU); }, "10f1020f", "cmn.w r0, #2");
  check([](encoder &e) { e.test(reg::r0, reg::r1); }, "0842", "tst r0, r1");
  check([](encoder &e) { e.test(reg::r0, 1); }, "10f0010f", "tst.w r0, #1");
  check([](encoder &e) { e.shift(shift_op::lsl, flags::any, reg::r0, reg::r1, 31); }, "c807", "lsls r0, r1, #31");
  check([](encoder &e) { e.shift(shift_op::ror, flags::any, reg::r0, reg::r1, 8); }, "4fea3120", "ror.w r0, r1, #8");
  check([](encoder &e) { e.shift(shift_op::asr, flags::any, reg::r0, reg::r0, reg::r1); }, "0841", "asrs r0, r1");
  check([](encoder &e) { e.shift(shift_op::ror, flags::any, reg::r0, reg::r0, reg::r1); }, "c841", "rors r0, r1");
  check([](encoder &e) { e.shift(shift_op::lsr, flags::keep, reg::r0, reg::r0, reg::r1); }, "20fa01f0",
        "lsr.w r0, r0, r1");
  check([](encoder &e) { e.multiply(flags::any, reg::r0, reg::r0, reg::r1); }, "4843", "muls r0, r1, r0");
  check([](encoder &e) { e.multiply(flags::keep, reg::r0, reg::r0, reg::r1); }, "01fb00f0", "mul r0, r1, r0");
  check([](encoder &e) { e.multiply_add(reg::r0, reg::r1, reg::r2, reg::r3); }, "01fb0230", "mla r0, r1, r2, r3");
  check([](encoder &e) { e.multiply_subtract(reg::r0, reg::r1, reg::r2, reg::r3); }, "01fb1230", "mls r0, r1, r2, r3");
  check([](encoder &e) { e.multiply_long(long_op::umull, reg::r0, reg::r1, reg::r2, reg::r3); }, "a2fb0301",
        "umull r0, r1, r2, r3");
  check([](encoder &e) { e.multiply_long(long_op::smlal, reg::r0, reg::r1, reg::r2, reg::r3); }, "c2fb0301",
        "smlal r0, r1, r2, r3");
  check([](encoder &e) { e.divide(true, reg::r0, reg::r1, reg::r2); }, "91fbf2f0", "sdiv r0, r1, r2");
  check([](encoder &e) { e.divide(false, reg::r0, reg::r1, reg::r2); }, "b1fbf2f0", "udiv r0, r1, r2");
  check([](encoder &e) { e.bits(bit_op::rev, reg::r0, reg::r1); }, "08ba", "rev r0, r1");
  check([](encoder &e) { e.bits(bit_op::rev, reg::r0, reg::r9); }, "99fa89f0", "rev.w r0, r9");
  check([](encoder &e) { e.bits(bit_op::rbit, reg::r0, reg::r1); }, "91faa1f0", "rbit r0, r1");
  check([](encoder &e) { e.bits(bit_op::clz, reg::r0, reg::r1); }, "b1fa81f0", "clz r0, r1");
  check([](encoder &e) { e.extend(access::u8, reg::r0, reg::r1); }, "c8b2", "uxtb r0, r1");
  check([](encoder &e) { e.extend(access::s16, reg::r8, reg::r1); }, "0ffa81f8", "sxth.w r8, r1");
  check([](encoder &e) { e.extract(false, reg::r0, reg::r1, 5, 9); }, "c1f34810", "ubfx r0, r1, #5, #9");
  check([](encoder &e) { e.extract(true, reg::r0, reg::r1, 31, 1); }, "41f3c070", "sbfx r0, r1, #31, #1");
  check([](encoder &e) { e.insert(reg::r0, reg::r1, 5, 9); }, "61f34d10", "bfi r0, r1, #5, #9");
  check([](encoder &e) { e.load(access::w32, reg::r0, reg::r1, 124); }, "c86f", "ldr r0, [r1, #124]");
  check([](encoder &e) { e.load(access::w32, reg::r0, reg::r1, 125); }, "d1f87d00", "ldr.w r0, [r1, #125]");
  check([](encoder &e) { e.load(access::w32, reg::r0, reg::sp, 1020); }, "ff98", "ldr r0, [sp, #1020]");
  check([](encoder &e) { e.load(access::u16, reg::r0, reg::r1, -2); }, "31f8020c", "ldrh r0, [r1, #-2]");
  check([](encoder &e) { e.load(access::s8, reg::r0, reg::r1, 0); }, "91f90000", "ldrsb.w r0, [r1]");
  check([](encoder &e) { e.store(access::u8, reg::r0, reg::r1, 31); }, "c877", "strb r0, [r1, #31]");
  check([](encoder &e) { e.store(access::w32, reg::r9, reg::r1, 4095); }, "c1f8ff9f", "str.w r9, [r1, #4095]");
  check([](encoder &e) { e.load(access::s16, reg::r0, reg::r1, reg::r2, 0); }, "885e", "ldrsh r0, [r1, r2]");
  check([](encoder &e) { e.load(access::w32, reg::r0, reg::r1, reg::r2, 2); }, "51f82200",
        "ldr.w r0, [r1, r2, lsl #2]");
  check([](encoder &e) { e.store(access::u16, reg::r0, reg::r1, reg::r2, 0); }, "8852", "strh r0, [r1, r2]");
  check([](encoder &e) { e.load_pair(reg::r2, reg::r9, reg::r0, -1020); }, "50e9ff29", "ldrd r2, r9, [r0, #-1020]");
  check([](encoder &e) { e.store_pair(reg::r8, reg::r1, reg::sp, 8); }, "cde90281", "strd r8, r1, [sp, #8]");
  check([](encoder &e) { e.push(reg_list{}.with(reg::r4).with(reg::lr)); }, "10b5", "push {r4, lr}");
  check([](encoder &e) { e.push(reg_list{}.with(reg::r4).with(reg::r8)); }, "2de91001", "push.w {r4, r8}");
  check([](encoder &e) { e.push(reg_list{}.with(reg::r8)); }, "4df8048d", "str r8, [sp, #-4]!");
  check([](encoder &e) { e.pop(reg_list{}.with(reg::r4).with(reg::pc)); }, "10bd", "pop {r4, pc}");
  check([](encoder &e) { e.pop(reg_list{}.with(reg::r8).with(reg::pc)); }, "bde80081", "pop.w {r8, pc}");
  check([](encoder &e) { e.pop(reg_list{}.with(reg::lr)); }, "5df804eb", "ldr lr, [sp], #4");
  check([](encoder &e) { e.jump(reg::lr); }, "7047", "bx lr");
  check([](encoder &e) { e.call(reg::r3); }, "9847", "blx r3");
  check([](encoder &e) { e.trap(); }, "00de", "udf #0");
}

TEST_F(ThumbEncoder, Immediates) {
  EXPECT_EQ(immediate(0).value(), 0U);
  EXPECT_EQ(immediate(0x00AB00ABU).value(), 0x1ABU);
  EXPECT_EQ(immediate(0xAB00AB00U).value(), 0x2ABU);
  EXPECT_EQ(immediate(0xABABABABU).value(), 0x3ABU);
  EXPECT_EQ(immediate(0xFF000000U).value(), 0x47FU);
  EXPECT_EQ(immediate(0x100U).value(), 0xF80U);
  EXPECT_FALSE(immediate(0x101U).has_value());
  EXPECT_FALSE(immediate(0x80000001U).has_value());
  EXPECT_TRUE(can_add(0xFFFFF001U));
  EXPECT_FALSE(can_add(0xFFFFEFFFU));
  EXPECT_FALSE(can_add_and_set(0xFFFFF001U));
}

// In an `if_then`, the short instructions leave the flags alone.
TEST_F(ThumbEncoder, Conditional) {
  encoder e = fresh();
  e.if_then(cond::less, 2, 1);
  e.move_immediate(reg::r0, 1, flags::keep);
  e.alu(alu_op::add, flags::set, reg::r1, reg::r1, 1);
  e.alu(alu_op::add, flags::keep, reg::r1, reg::r1, 1);
  e.move_immediate(reg::r0, 1, flags::keep);
  EXPECT_EQ(hex(e), "babf"     // itte lt
                    "0120"     // movlt r0, #1
                    "11f10101" // addslt.w r1, r1, #1
                    "491c"     // addge r1, r1, #1
                    "4ff00100" // mov.w r0, #1
  );
}

TEST_F(ThumbEncoder, JumpsInBothDirections) {
  encoder e = fresh();
  const label top = e.new_label();
  const label end = e.new_label();
  e.bind(top);
  e.jump_if(cond::equal, end);
  e.jump(top);
  e.call(top);
  e.jump(end);
  e.bind(end);
  e.trap();
  ASSERT_TRUE(e.try_finish().has_value());
  EXPECT_EQ(hex(e), "00f00580"
                    "fce7"
                    "fff7fbff"
                    "00f000b8"
                    "00de");
}

// Addresses count from a multiple of 4, wherever the instruction is.
TEST_F(ThumbEncoder, TableOfJumps) {
  encoder e = fresh();
  const label top = e.new_label();
  e.bind(top);
  e.address_after(reg::lr, 11);
  e.trap();
  e.address_after(reg::lr, 11);
  e.address_after(reg::r3, 2049);
  e.jump_long(top);
  ASSERT_TRUE(e.try_finish().has_value());
  EXPECT_EQ(hex(e), "0ff2070e" // adr.w lr, #7
                    "00de"
                    "0ff2090e" // adr.w lr, #9
                    "0ff2ff73" // adr.w r3, #2047
                    "fff7f7bf" // b.w, although a short one would reach
  );
}

// The furthest that each form reaches, and one instruction more.
TEST_F(ThumbEncoder, Reach) {
  for (const bool further : {false, true}) {
    const std::size_t more = further ? 2U : 0U;
    encoder a = fresh();
    const label top = a.new_label();
    a.bind(top);
    fill(a, 252U + more);
    a.jump_if(cond::not_equal, top);
    EXPECT_EQ(a.size(), 252U + more + (further ? 4U : 2U));
    EXPECT_TRUE(a.try_finish().has_value());

    encoder b = fresh();
    const label start = b.new_label();
    b.bind(start);
    fill(b, 2044U + more);
    b.jump(start);
    EXPECT_EQ(b.size(), 2044U + more + (further ? 4U : 2U));
    EXPECT_TRUE(b.try_finish().has_value());

    encoder c = fresh();
    const label far = c.new_label();
    c.jump_if(cond::not_equal, far);
    fill(c, (std::size_t{1} << 20U) - 2U + more);
    c.bind(far);
    const auto done = c.try_finish();
    EXPECT_EQ(done.has_value(), !further);
    if (further) {
      EXPECT_EQ(done.error(), reloco::error::out_of_range);
    }
  }
}

TEST_F(ThumbEncoder, WordsAfterTheCode) {
  encoder e = fresh();
  const label word = e.new_label();
  e.trap();
  e.load_word(reg::r3, word);
  e.jump(reg::r3);
  e.align(4);
  e.bind(word);
  e.word(0x12345678U);
  ASSERT_TRUE(e.try_finish().has_value());
  EXPECT_EQ(hex(e), "00de"
                    "dff80430" // ldr.w r3, [pc, #4], from the multiple of 4 before
                    "1847"
                    "78563412");
}

TEST_F(ThumbEncoder, RefusesUnboundLabel) {
  encoder e = fresh();
  const label nowhere = e.new_label();
  e.jump(nowhere);
  const auto done = e.try_finish();
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error(), reloco::error::invalid_argument);
}

TEST_F(ThumbEncoder, Atomics) {
  check([](encoder &e) { e.load_exclusive(access::u8, reg::r3, reg::r9); }, "d9e84f3f", "ldrexb r3, [r9]");
  check([](encoder &e) { e.store_exclusive(access::u8, reg::r2, reg::r1, reg::r12); }, "cce8421f",
        "strexb r2, r1, [r12]");
  check([](encoder &e) { e.load_exclusive(access::u16, reg::r3, reg::r9); }, "d9e85f3f", "ldrexh r3, [r9]");
  check([](encoder &e) { e.store_exclusive(access::u16, reg::r2, reg::r1, reg::r12); }, "cce8521f",
        "strexh r2, r1, [r12]");
  check([](encoder &e) { e.load_exclusive(access::w32, reg::r3, reg::r9); }, "59e8003f", "ldrex r3, [r9]");
  check([](encoder &e) { e.store_exclusive(access::w32, reg::r2, reg::r1, reg::r12); }, "4ce80012",
        "strex r2, r1, [r12]");
  check([](encoder &e) { e.barrier(); }, "bff35b8f", "dmb ish");
}

} // namespace
