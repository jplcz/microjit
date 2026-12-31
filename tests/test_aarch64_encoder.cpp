// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <microjit/arch/aarch64/encoder.hpp>

#include <reloco/default_allocator.hpp>
#include <reloco/error.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace {

using namespace microjit::arch::aarch64;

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
  for (std::size_t i = 0; i < bytes; i += 4U) {
    e.trap();
  }
}

class Aarch64Encoder : public ::testing::Test {};

// The expected bytes are those of LLVM's assembler.
TEST_F(Aarch64Encoder, Instructions) {
  check([](encoder &e) { e.move(width::w64, reg::x0, reg::x9); }, "e00309aa", "mov x0, x9");
  check([](encoder &e) { e.move(width::w32, reg::x0, reg::x9); }, "e003092a", "mov w0, w9");
  check([](encoder &e) { e.move_immediate(reg::x3, 0x1234); }, "834682d2", "mov x3, #0x1234");
  check([](encoder &e) { e.move_immediate(reg::x3, 0xFFFFFFFFFFFFFFFEU); }, "23008092", "mov x3, #-2");
  check([](encoder &e) { e.move_immediate(reg::x3, 0xFFFF1234U); }, "63b99d12", "mov w3, #0xffff1234");
  check([](encoder &e) { e.move_immediate(reg::x3, 0x0F0F0F0F0F0F0F0FU); }, "e3cf00b2", "mov x3, #0x0f0f0f0f0f0f0f0f");
  check([](encoder &e) { e.move_immediate(reg::x9, 0x123456780000U); }, "09cfaad28946c2f2",
        "movz x9, #0x5678, lsl #16; movk x9, #0x1234, lsl #32");
  check([](encoder &e) { e.sum(sum_op::add, width::w64, reg::x0, reg::x1, reg::x2); }, "2000028b", "add x0, x1, x2");
  check([](encoder &e) { e.sum(sum_op::subs, width::w32, reg::x0, reg::x1, shifted{reg::x2, shift_op::asr, 7}); },
        "201c826b", "subs w0, w1, w2, asr #7");
  check([](encoder &e) { e.sum(sum_op::sub, width::w64, reg::sp, reg::sp, std::uint64_t{0x3000}); }, "ff0f40d1",
        "sub sp, sp, #3, lsl #12");
  check([](encoder &e) { e.sum(sum_op::add, width::w32, reg::x4, reg::x5, std::uint64_t{0xFFFFFFFFU}); }, "a4040051",
        "sub w4, w5, #1");
  check([](encoder &e) { e.sum(sum_op::add, width::w64, reg::sp, reg::sp, reg::x16, part::u64, 0); }, "ff63308b",
        "add sp, sp, x16, uxtx");
  check([](encoder &e) { e.sum(sum_op::add, width::w64, reg::x0, reg::x1, reg::x2, part::s32, 2); }, "20c8228b",
        "add x0, x1, w2, sxtw #2");
  check([](encoder &e) { e.sum_with_carry(sum_op::adds, width::w64, reg::x0, reg::x1, reg::x2); }, "200002ba",
        "adcs x0, x1, x2");
  check([](encoder &e) { e.compare(width::w32, reg::x7, std::uint64_t{10}); }, "ff280071", "cmp w7, #10");
  check([](encoder &e) { e.compare(width::w64, reg::x7, reg::x8); }, "ff0008eb", "cmp x7, x8");
  check([](encoder &e) { e.logic(logic_op::and_, width::w32, reg::x0, reg::x1, std::uint64_t{0xFF}); }, "201c0012",
        "and w0, w1, #0xff");
  check([](encoder &e) { e.logic(logic_op::eor, width::w64, reg::x0, reg::x1, std::uint64_t{0xFFFF0000FFFF0000U}); },
        "203c10d2", "eor x0, x1, #0xffff0000ffff0000");
  check([](encoder &e) { e.logic(logic_op::orn, width::w64, reg::x0, reg::zr, reg::x1); }, "e00321aa", "mvn x0, x1");
  check([](encoder &e) { e.shift(shift_op::lsl, width::w64, reg::x0, reg::x1, 5U); }, "20e87bd3", "lsl x0, x1, #5");
  check([](encoder &e) { e.shift(shift_op::ror, width::w32, reg::x0, reg::x1, reg::x2); }, "202cc21a",
        "ror w0, w1, w2");
  check([](encoder &e) { e.extract(true, width::w64, reg::x0, reg::x1, 0, 32); }, "207c4093", "sxtw x0, w1");
  check([](encoder &e) { e.extract(false, width::w32, reg::x0, reg::x1, 8, 8); }, "203c0853", "ubfx w0, w1, #8, #8");
  check([](encoder &e) { e.multiply_subtract(width::w64, reg::x0, reg::x1, reg::x2, reg::x3); }, "208c029b",
        "msub x0, x1, x2, x3");
  check([](encoder &e) { e.multiply_long(false, reg::x0, reg::x1, reg::x2); }, "207ca29b", "umull x0, w1, w2");
  check([](encoder &e) { e.multiply_high(true, reg::x0, reg::x1, reg::x2); }, "207c429b", "smulh x0, x1, x2");
  check([](encoder &e) { e.divide(false, width::w64, reg::x0, reg::x1, reg::x2); }, "2008c29a", "udiv x0, x1, x2");
  check([](encoder &e) { e.bits(bit_op::rev, width::w64, reg::x0, reg::x1); }, "200cc0da", "rev x0, x1");
  check([](encoder &e) { e.bits(bit_op::clz, width::w32, reg::x0, reg::x1); }, "2010c05a", "clz w0, w1");
  check([](encoder &e) { e.select(select_op::invert, width::w64, reg::x0, reg::x1, reg::zr, cond::not_equal); },
        "20109fda", "csinv x0, x1, xzr, ne");
  check([](encoder &e) { e.set_if(reg::x5, cond::below); }, "e5279f1a", "cset w5, lo");
  check([](encoder &e) { e.load(access::w64, reg::x0, reg::sp, 32760); }, "e0ff7ff9", "ldr x0, [sp, #32760]");
  check([](encoder &e) { e.load(access::s16, reg::x0, reg::x1, -2); }, "20e09f78", "ldursh x0, [x1, #-2]");
  check([](encoder &e) { e.store(access::u8, reg::zr, reg::x1, 4095); }, "3ffc3f39", "strb wzr, [x1, #4095]");
  check([](encoder &e) { e.load(access::w32, reg::x0, reg::x1, reg::x2, part::u64, true); }, "207862b8",
        "ldr w0, [x1, x2, lsl #2]");
  check([](encoder &e) { e.store(access::w64, reg::x0, reg::x1, reg::x2, part::u32, false); }, "204822f8",
        "str x0, [x1, w2, uxtw]");
  check([](encoder &e) { e.push_pair(reg::fp, reg::lr, 32); }, "fd7bbea9", "stp x29, x30, [sp, #-32]!");
  check([](encoder &e) { e.store_pair(reg::x19, reg::x20, reg::sp, 16); }, "f35301a9", "stp x19, x20, [sp, #16]");
  check([](encoder &e) { e.load_pair(reg::x19, reg::x20, reg::sp, 16); }, "f35341a9", "ldp x19, x20, [sp, #16]");
  check([](encoder &e) { e.pop_pair(reg::fp, reg::lr, 32); }, "fd7bc2a8", "ldp x29, x30, [sp], #32");
  check([](encoder &e) { e.call(reg::x16); }, "00023fd6", "blr x16");
  check([](encoder &e) { e.jump(reg::x16); }, "00021fd6", "br x16");
  check([](encoder &e) { e.address_after(reg::x17, 12); }, "71000010", "adr x17, #12");
  check([](encoder &e) { e.address_after(reg::x3, 1048572); }, "e3ff7f10", "adr x3, #1048572");
  check([](encoder &e) { e.ret(); }, "c0035fd6", "ret");
  check([](encoder &e) { e.trap(); }, "000020d4", "brk #0");
}

TEST_F(Aarch64Encoder, LogicImmediates) {
  for (const width w : {width::w32, width::w64}) {
    EXPECT_FALSE(logic_immediate(w, 0));
    EXPECT_FALSE(logic_immediate(w, 0xFFFFFFFFFFFFFFFFU));
    EXPECT_FALSE(logic_immediate(w, 5));
    EXPECT_TRUE(logic_immediate(w, 1));
    EXPECT_TRUE(logic_immediate(w, 0x5555555555555555U));
    EXPECT_TRUE(logic_immediate(w, 0x80000001U) || w == width::w64);
  }
  EXPECT_FALSE(logic_immediate(width::w32, 0xFFFFFFFFU));
  EXPECT_TRUE(logic_immediate(width::w64, 0xFFFFFFFFU));
  // All rows of ones that go around.
  std::size_t count = 0;
  for (unsigned ones = 1; ones < 64U; ++ones) {
    const std::uint64_t row = (std::uint64_t{1} << ones) - 1U;
    for (unsigned by = 0; by < 64U; ++by) {
      count += logic_immediate(width::w64, by == 0U ? row : row >> by | row << (64U - by)) ? 1U : 0U;
    }
  }
  EXPECT_EQ(count, 63U * 64U);
}

TEST_F(Aarch64Encoder, SumsWithNumbers) {
  EXPECT_TRUE(can_add(width::w64, 4095));
  EXPECT_FALSE(can_add(width::w64, 4097));
  EXPECT_TRUE(can_add(width::w64, 0xFFF000));
  EXPECT_FALSE(can_add(width::w64, 0x1000000));
  EXPECT_TRUE(can_add(width::w64, std::uint64_t{0} - 4095U));
  EXPECT_FALSE(can_add(width::w64, 0xFFFFFFFFU));
  EXPECT_TRUE(can_add(width::w32, 0xFFFFFFFFU));
}

TEST_F(Aarch64Encoder, Labels) {
  encoder e = fresh();
  const label start = e.new_label();
  const label end = e.new_label();
  e.bind(start);
  e.trap();
  e.jump_if(cond::not_equal, start);
  e.jump_if_zero(width::w64, reg::x3, end);
  e.jump_if_not_zero(width::w32, reg::x4, start);
  e.load_word(reg::x5, end);
  e.jump(end);
  e.call(start);
  e.align(16);
  e.bind(end);
  e.word(0x1122334455667788U);
  ASSERT_TRUE(e.try_finish().has_value());
  EXPECT_EQ(hex(e), "000020d4e1ffff54c30000b4a4ffff358500005803000014faffff97000020d48877665544332211");
  EXPECT_EQ(e.position(end), 32U);
}

TEST_F(Aarch64Encoder, Reach) {
  constexpr std::size_t far = std::size_t{1} << 20U;
  for (const bool fits : {true, false}) {
    encoder forwards = fresh();
    const label end = forwards.new_label();
    forwards.jump_if(cond::equal, end);
    fill(forwards, far - (fits ? 8U : 4U));
    forwards.bind(end);
    EXPECT_EQ(forwards.try_finish().has_value(), fits);

    encoder back = fresh();
    const label start = back.new_label();
    back.bind(start);
    fill(back, far + (fits ? 0U : 4U));
    back.load_word(reg::x0, start);
    const auto done = back.try_finish();
    ASSERT_EQ(done.has_value(), fits);
    if (!fits) {
      EXPECT_EQ(done.error(), reloco::error::out_of_range);
    }
  }
  // Jumps without a condition reach further.
  encoder e = fresh();
  const label end = e.new_label();
  e.jump(end);
  fill(e, 2U * far);
  e.bind(end);
  EXPECT_TRUE(e.try_finish().has_value());
}

TEST_F(Aarch64Encoder, RefusesUnboundLabel) {
  encoder e = fresh();
  const label nowhere = e.new_label();
  e.jump(nowhere);
  const auto done = e.try_finish();
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error(), reloco::error::invalid_argument);
}

TEST_F(Aarch64Encoder, Atomics) {
  check([](encoder &e) { e.load_acquire(access::u8, reg::x3, reg::x5); }, "a3fcdf08", "ldarb w3, [x5]");
  check([](encoder &e) { e.store_release(access::u8, reg::x3, reg::sp); }, "e3ff9f08", "stlrb w3, [sp]");
  check([](encoder &e) { e.load_exclusive(access::u8, false, reg::x3, reg::x5); }, "a37c5f08", "ldxrb w3, [x5]");
  check([](encoder &e) { e.load_exclusive(access::u8, true, reg::x3, reg::x5); }, "a3fc5f08", "ldaxrb w3, [x5]");
  check([](encoder &e) { e.store_exclusive(access::u8, false, reg::x14, reg::x3, reg::x5); }, "a37c0e08",
        "stxrb w14, w3, [x5]");
  check([](encoder &e) { e.store_exclusive(access::u8, true, reg::x14, reg::zr, reg::x5); }, "bffc0e08",
        "stlxrb w14, wzr, [x5]");
  check([](encoder &e) { e.compare_exchange(access::u8, true, true, reg::x3, reg::x4, reg::x5); }, "a4fce308",
        "casalb w3, w4, [x5]");
  check([](encoder &e) { e.load_acquire(access::u16, reg::x3, reg::x5); }, "a3fcdf48", "ldarh w3, [x5]");
  check([](encoder &e) { e.store_release(access::u16, reg::x3, reg::sp); }, "e3ff9f48", "stlrh w3, [sp]");
  check([](encoder &e) { e.load_exclusive(access::u16, false, reg::x3, reg::x5); }, "a37c5f48", "ldxrh w3, [x5]");
  check([](encoder &e) { e.load_exclusive(access::u16, true, reg::x3, reg::x5); }, "a3fc5f48", "ldaxrh w3, [x5]");
  check([](encoder &e) { e.store_exclusive(access::u16, false, reg::x14, reg::x3, reg::x5); }, "a37c0e48",
        "stxrh w14, w3, [x5]");
  check([](encoder &e) { e.store_exclusive(access::u16, true, reg::x14, reg::zr, reg::x5); }, "bffc0e48",
        "stlxrh w14, wzr, [x5]");
  check([](encoder &e) { e.compare_exchange(access::u16, true, true, reg::x3, reg::x4, reg::x5); }, "a4fce348",
        "casalh w3, w4, [x5]");
  check([](encoder &e) { e.load_acquire(access::w32, reg::x3, reg::x5); }, "a3fcdf88", "ldar w3, [x5]");
  check([](encoder &e) { e.store_release(access::w32, reg::x3, reg::sp); }, "e3ff9f88", "stlr w3, [sp]");
  check([](encoder &e) { e.load_exclusive(access::w32, false, reg::x3, reg::x5); }, "a37c5f88", "ldxr w3, [x5]");
  check([](encoder &e) { e.load_exclusive(access::w32, true, reg::x3, reg::x5); }, "a3fc5f88", "ldaxr w3, [x5]");
  check([](encoder &e) { e.store_exclusive(access::w32, false, reg::x14, reg::x3, reg::x5); }, "a37c0e88",
        "stxr w14, w3, [x5]");
  check([](encoder &e) { e.store_exclusive(access::w32, true, reg::x14, reg::zr, reg::x5); }, "bffc0e88",
        "stlxr w14, wzr, [x5]");
  check([](encoder &e) { e.compare_exchange(access::w32, true, true, reg::x3, reg::x4, reg::x5); }, "a4fce388",
        "casal w3, w4, [x5]");
  check([](encoder &e) { e.load_acquire(access::w64, reg::x3, reg::x5); }, "a3fcdfc8", "ldar x3, [x5]");
  check([](encoder &e) { e.store_release(access::w64, reg::x3, reg::sp); }, "e3ff9fc8", "stlr x3, [sp]");
  check([](encoder &e) { e.load_exclusive(access::w64, false, reg::x3, reg::x5); }, "a37c5fc8", "ldxr x3, [x5]");
  check([](encoder &e) { e.load_exclusive(access::w64, true, reg::x3, reg::x5); }, "a3fc5fc8", "ldaxr x3, [x5]");
  check([](encoder &e) { e.store_exclusive(access::w64, false, reg::x14, reg::x3, reg::x5); }, "a37c0ec8",
        "stxr w14, x3, [x5]");
  check([](encoder &e) { e.store_exclusive(access::w64, true, reg::x14, reg::zr, reg::x5); }, "bffc0ec8",
        "stlxr w14, xzr, [x5]");
  check([](encoder &e) { e.compare_exchange(access::w64, true, true, reg::x3, reg::x4, reg::x5); }, "a4fce3c8",
        "casal x3, x4, [x5]");
  check([](encoder &e) { e.atomic(atomic_op::add, access::w32, false, false, reg::x3, reg::x4, reg::x5); }, "a40023b8",
        "ldadd w3, w4, [x5]");
  check([](encoder &e) { e.atomic(atomic_op::clear, access::w32, false, false, reg::x3, reg::x4, reg::x5); },
        "a41023b8", "ldclr w3, w4, [x5]");
  check([](encoder &e) { e.atomic(atomic_op::eor, access::w32, false, false, reg::x3, reg::x4, reg::x5); }, "a42023b8",
        "ldeor w3, w4, [x5]");
  check([](encoder &e) { e.atomic(atomic_op::set, access::w32, false, false, reg::x3, reg::x4, reg::x5); }, "a43023b8",
        "ldset w3, w4, [x5]");
  check([](encoder &e) { e.atomic(atomic_op::smax, access::w32, false, false, reg::x3, reg::x4, reg::x5); }, "a44023b8",
        "ldsmax w3, w4, [x5]");
  check([](encoder &e) { e.atomic(atomic_op::smin, access::w32, false, false, reg::x3, reg::x4, reg::x5); }, "a45023b8",
        "ldsmin w3, w4, [x5]");
  check([](encoder &e) { e.atomic(atomic_op::umax, access::w32, false, false, reg::x3, reg::x4, reg::x5); }, "a46023b8",
        "ldumax w3, w4, [x5]");
  check([](encoder &e) { e.atomic(atomic_op::umin, access::w32, false, false, reg::x3, reg::x4, reg::x5); }, "a47023b8",
        "ldumin w3, w4, [x5]");
  check([](encoder &e) { e.atomic(atomic_op::swap, access::w32, false, false, reg::x3, reg::x4, reg::x5); }, "a48023b8",
        "swp w3, w4, [x5]");
  check([](encoder &e) { e.atomic(atomic_op::add, access::u8, true, false, reg::x3, reg::x4, reg::x5); }, "a400a338",
        "ldaddab w3, w4, [x5]");
  check([](encoder &e) { e.atomic(atomic_op::add, access::u16, false, true, reg::x3, reg::x4, reg::x5); }, "a4006378",
        "ldaddlh w3, w4, [x5]");
  check([](encoder &e) { e.atomic(atomic_op::add, access::w64, true, true, reg::x3, reg::x4, reg::x5); }, "a400e3f8",
        "ldaddal x3, x4, [x5]");
  check([](encoder &e) { e.compare_exchange(access::w32, true, false, reg::x3, reg::x4, reg::x5); }, "a47ce388",
        "casa w3, w4, [x5]");
  check([](encoder &e) { e.compare_exchange(access::w32, false, true, reg::x3, reg::x4, reg::x5); }, "a4fca388",
        "casl w3, w4, [x5]");
  check([](encoder &e) { e.barrier(false); }, "bf3b03d5", "dmb ish");
  check([](encoder &e) { e.barrier(true); }, "bf3903d5", "dmb ishld");
}

} // namespace
