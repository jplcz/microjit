// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <microjit/arch/riscv/encoder.hpp>

#include <reloco/default_allocator.hpp>
#include <reloco/error.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace {

using namespace microjit::arch::riscv;

encoder fresh(width w = width::w64, distance d = distance::near) { return encoder(reloco::default_allocator(), w, d); }

std::string hex(const encoder &e) {
  const std::string digits = "0123456789abcdef";
  std::string text;
  for (const std::uint8_t byte : e.code()) {
    text.push_back(digits.at(byte >> 4U));
    text.push_back(digits.at(byte & 15U));
  }
  return text;
}

template <class Emit> void check(width w, Emit emit, const std::string &bytes, const std::string &text) {
  encoder e = fresh(w);
  emit(e);
  EXPECT_EQ(hex(e), bytes) << text;
}

void fill(encoder &e, std::size_t bytes) {
  for (std::size_t i = 0; i < bytes; i += 4U) {
    e.trap();
  }
}

class RiscvEncoder : public ::testing::Test {};

// The expected bytes are those of LLVM's assembler.
TEST_F(RiscvEncoder, Instructions) {
  check(width::w64, [](encoder &e) { e.move(reg::a0, reg::s1); }, "13850400", "mv a0, s1");
  check(width::w64, [](encoder &e) { e.load_immediate(reg::a0, 5); }, "13055000", "li a0, 5");
  check(
      width::w64, [](encoder &e) { e.load_immediate(reg::a0, 0x7FFFFFFF); }, "370500801b05f5ff",
      "lui a0, 0x80000; addiw a0, a0, -1");
  check(
      width::w64, [](encoder &e) { e.load_immediate(reg::a0, 0xFFFFFFFFU); }, "1305f0ff13550502",
      "addi a0, zero, -1; srli a0, a0, 32");
  check(width::w64, [](encoder &e) { e.load_immediate(reg::a0, 0xFFFFFFFFFFFFF000U); }, "37f5ffff", "lui a0, 0xfffff");
  check(width::w64, [](encoder &e) { e.alu(op::add, reg::a0, reg::a1, reg::a2); }, "3385c500", "add a0, a1, a2");
  check(width::w64, [](encoder &e) { e.alu(op::subw, reg::a0, reg::a1, reg::a2); }, "3b85c540", "subw a0, a1, a2");
  check(width::w64, [](encoder &e) { e.alu(op::mulhu, reg::a0, reg::a1, reg::a2); }, "33b5c502", "mulhu a0, a1, a2");
  check(width::w64, [](encoder &e) { e.alu(op::remw, reg::a0, reg::a1, reg::a2); }, "3be5c502", "remw a0, a1, a2");
  check(width::w64, [](encoder &e) { e.alu(op::sh3add, reg::a0, reg::a1, reg::a2); }, "33e5c520", "sh3add a0, a1, a2");
  check(width::w64, [](encoder &e) { e.alu(op::add_uw, reg::a0, reg::a1, reg::a2); }, "3b85c508", "add.uw a0, a1, a2");
  check(
      width::w64, [](encoder &e) { e.alu(op::czero_eqz, reg::a0, reg::a1, reg::a2); }, "33d5c50e",
      "czero.eqz a0, a1, a2");
  check(width::w64, [](encoder &e) { e.alu(op::minu, reg::t6, reg::s11, reg::a7); }, "b3df1d0b", "minu t6, s11, a7");
  check(width::w64, [](encoder &e) { e.alu(op_imm::add, reg::sp, reg::sp, -2048); }, "13010180", "addi sp, sp, -2048");
  check(width::w64, [](encoder &e) { e.alu(op_imm::sltu, reg::a0, reg::a1, 1); }, "13b51500", "seqz a0, a1");
  check(width::w64, [](encoder &e) { e.shift(shift_op::sra, reg::a0, reg::a1, 63); }, "13d5f543", "srai a0, a1, 63");
  check(width::w64, [](encoder &e) { e.shift(shift_op::rorw, reg::a0, reg::a1, 31); }, "1bd5f561", "roriw a0, a1, 31");
  check(width::w64, [](encoder &e) { e.unary(unary_op::cpopw, reg::a0, reg::a1); }, "1b952560", "cpopw a0, a1");
  check(width::w64, [](encoder &e) { e.unary(unary_op::rev8_64, reg::a0, reg::a1); }, "13d5856b", "rev8 a0, a1");
  check(width::w64, [](encoder &e) { e.load(access::u32, reg::a0, reg::sp, 2047); }, "0365f17f", "lwu a0, 2047(sp)");
  check(width::w64, [](encoder &e) { e.load(access::w64, reg::a0, reg::sp, -8); }, "033581ff", "ld a0, -8(sp)");
  check(width::w64, [](encoder &e) { e.store(access::w64, reg::ra, reg::sp, 2040); }, "233c117e", "sd ra, 2040(sp)");
  check(width::w64, [](encoder &e) { e.store(access::u8, reg::a0, reg::a1, -33); }, "a38fa5fc", "sb a0, -33(a1)");
  check(width::w64, [](encoder &e) { e.jump(reg::t6); }, "67800f00", "jr t6");
  check(width::w64, [](encoder &e) { e.address_here(reg::t5); }, "170f0000", "auipc t5, 0");
  check(width::w64, [](encoder &e) { e.jump(reg::t5, 12); }, "6700cf00", "jr 12(t5)");
  check(width::w64, [](encoder &e) { e.call(reg::t6); }, "e7800f00", "jalr t6");
  check(width::w64, [](encoder &e) { e.ret(); }, "67800000", "ret");
  check(width::w64, [](encoder &e) { e.trap(); }, "731000c0", "unimp");
}

TEST_F(RiscvEncoder, InstructionsFor32Bits) {
  check(
      width::w32, [](encoder &e) { e.load_immediate(reg::a0, 0x7FFFFFFF); }, "370500801305f5ff",
      "lui a0, 0x80000; addi a0, a0, -1");
  check(width::w32, [](encoder &e) { e.load_immediate(reg::a0, 0xFFFFFFFFU); }, "1305f0ff", "li a0, -1");
  check(width::w32, [](encoder &e) { e.unary(unary_op::rev8_32, reg::a0, reg::a1); }, "13d58569", "rev8 a0, a1");
  check(width::w32, [](encoder &e) { e.unary(unary_op::zext_h_32, reg::a0, reg::a1); }, "33c50508", "zext.h a0, a1");
}

/// What the instructions that load a number leave in the register.
std::uint64_t loaded(std::uint64_t n) {
  encoder e = fresh();
  e.load_immediate(reg::a0, n);
  EXPECT_LE(e.size(), 32U);
  std::uint64_t x = 0;
  for (std::size_t at = 0; at < e.size(); at += 4U) {
    std::uint32_t one = 0;
    for (std::size_t k = 0; k < 4U; ++k) {
      one |= std::uint32_t{e.code()[at + k]} << 8U * k;
    }
    const std::uint32_t twelve = one >> 20U;
    const std::uint64_t number = twelve < 2048U ? twelve : twelve - std::uint64_t{4096};
    const bool from_zero = (one >> 15U & 31U) == 0U;
    switch (one & 0x707FU) {
    case 0x13: // addi
      x = (from_zero ? 0U : x) + number;
      break;
    case 0x1B: // addiw
      x = (x + number) & 0xFFFFFFFFU;
      x = x >> 31U != 0U ? x | 0xFFFFFFFF00000000U : x;
      break;
    case 0x1013: // slli
      x <<= twelve;
      break;
    case 0x5013: // srli
      x >>= twelve;
      break;
    default: // lui
      EXPECT_EQ(one & 0x7FU, 0x37U);
      x = one & 0xFFFFF000U;
      x = x >> 31U != 0U ? x | 0xFFFFFFFF00000000U : x;
    }
  }
  return x;
}

TEST_F(RiscvEncoder, Numbers) {
  for (unsigned shift = 0; shift < 64U; ++shift) {
    for (const std::uint64_t each :
         {std::uint64_t{1}, std::uint64_t{0x7FF}, std::uint64_t{0x800}, std::uint64_t{0x801}, std::uint64_t{0xFFFFFFFF},
          std::uint64_t{0x123456789ABCDEF1}, std::uint64_t{0xFEDCBA9876543217}}) {
      const std::uint64_t n = each << shift;
      EXPECT_EQ(loaded(n), n);
      EXPECT_EQ(loaded(~n), ~n);
      EXPECT_EQ(loaded(each >> shift), each >> shift);
    }
  }
}

TEST_F(RiscvEncoder, Labels) {
  encoder e = fresh();
  const label start = e.new_label();
  const label end = e.new_label();
  e.bind(start);
  e.trap();
  e.branch(cond::not_equal, reg::a0, reg::a1, start);
  e.branch(cond::equal, reg::a2, reg::zero, end);
  e.jump(end);
  e.call(start);
  e.bind(end);
  e.trap();
  ASSERT_TRUE(e.try_finish().has_value());
  EXPECT_EQ(hex(e), "731000c0e31eb5fe630606006f008000eff01fff731000c0");
}

// Far branches have the opposite condition and jump over a `jal`; back to where it is near, they stay as they are.
TEST_F(RiscvEncoder, FarBranches) {
  encoder e = fresh(width::w64, distance::far);
  const label start = e.new_label();
  const label end = e.new_label();
  e.bind(start);
  e.branch(cond::less, reg::a0, reg::a1, end);
  e.branch(cond::less, reg::a0, reg::a1, start);
  fill(e, 8192);
  e.branch(cond::less, reg::a0, reg::a1, start);
  e.bind(end);
  ASSERT_TRUE(e.try_finish().has_value());
  const std::string all = hex(e);
  EXPECT_EQ(all.substr(0, 24), "6354b5006f200001e34cb5fe");
  EXPECT_EQ(all.substr(all.size() - 16U), "6354b5006fd01fff");
}

TEST_F(RiscvEncoder, Reach) {
  for (const bool fits : {true, false}) {
    encoder e = fresh();
    const label end = e.new_label();
    e.branch(cond::equal, reg::a0, reg::a1, end);
    fill(e, fits ? 4088 : 4092);
    e.bind(end);
    const auto done = e.try_finish();
    ASSERT_EQ(done.has_value(), fits);
    if (!fits) {
      EXPECT_EQ(done.error(), reloco::error::out_of_range);
    }
  }
}

// A word whose distance has the bit that the second instruction takes for a sign, and one without it.
TEST_F(RiscvEncoder, Words) {
  for (const bool sign : {false, true}) {
    encoder e = fresh();
    const label data = e.new_label();
    e.load_word(reg::a0, data);
    fill(e, sign ? 2040 : 2032);
    e.bind(data);
    e.word(0);
    ASSERT_TRUE(e.try_finish().has_value());
    EXPECT_EQ(hex(e).substr(0, 16), sign ? "1715000003350580" : "170500000335857f");
  }
}

TEST_F(RiscvEncoder, RefusesUnboundLabel) {
  encoder e = fresh();
  const label nowhere = e.new_label();
  e.jump(nowhere);
  const auto done = e.try_finish();
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error(), reloco::error::invalid_argument);
}

TEST_F(RiscvEncoder, Atomics) {
  check(
      width::w64, [](encoder &e) { e.atomic(atomic_op::add, access::s32, false, false, reg::a0, reg::a1, reg::a2); },
      "2f25b600", "amoadd.w a0, a1, (a2)");
  check(
      width::w64, [](encoder &e) { e.atomic(atomic_op::swap, access::s32, false, false, reg::a0, reg::a1, reg::a2); },
      "2f25b608", "amoswap.w a0, a1, (a2)");
  check(
      width::w64, [](encoder &e) { e.atomic(atomic_op::xor_, access::s32, false, false, reg::a0, reg::a1, reg::a2); },
      "2f25b620", "amoxor.w a0, a1, (a2)");
  check(
      width::w64, [](encoder &e) { e.atomic(atomic_op::or_, access::s32, false, false, reg::a0, reg::a1, reg::a2); },
      "2f25b640", "amoor.w a0, a1, (a2)");
  check(
      width::w64, [](encoder &e) { e.atomic(atomic_op::and_, access::s32, false, false, reg::a0, reg::a1, reg::a2); },
      "2f25b660", "amoand.w a0, a1, (a2)");
  check(
      width::w64, [](encoder &e) { e.atomic(atomic_op::min, access::s32, false, false, reg::a0, reg::a1, reg::a2); },
      "2f25b680", "amomin.w a0, a1, (a2)");
  check(
      width::w64, [](encoder &e) { e.atomic(atomic_op::max, access::s32, false, false, reg::a0, reg::a1, reg::a2); },
      "2f25b6a0", "amomax.w a0, a1, (a2)");
  check(
      width::w64, [](encoder &e) { e.atomic(atomic_op::minu, access::s32, false, false, reg::a0, reg::a1, reg::a2); },
      "2f25b6c0", "amominu.w a0, a1, (a2)");
  check(
      width::w64, [](encoder &e) { e.atomic(atomic_op::maxu, access::s32, false, false, reg::a0, reg::a1, reg::a2); },
      "2f25b6e0", "amomaxu.w a0, a1, (a2)");
  check(
      width::w64, [](encoder &e) { e.atomic(atomic_op::add, access::w64, true, false, reg::zero, reg::a1, reg::a2); },
      "2f30b604", "amoadd.d.aq zero, a1, (a2)");
  check(
      width::w64, [](encoder &e) { e.atomic(atomic_op::add, access::w64, false, true, reg::a0, reg::a1, reg::a2); },
      "2f35b602", "amoadd.d.rl a0, a1, (a2)");
  check(
      width::w64, [](encoder &e) { e.atomic(atomic_op::add, access::w64, true, true, reg::a0, reg::a1, reg::a2); },
      "2f35b606", "amoadd.d.aqrl a0, a1, (a2)");
  check(
      width::w64, [](encoder &e) { e.load_reserved(access::s32, true, true, reg::t4, reg::t6); }, "afae0f16",
      "lr.w.aqrl t4, (t6)");
  check(
      width::w64, [](encoder &e) { e.load_reserved(access::w64, true, false, reg::t4, reg::t6); }, "afbe0f14",
      "lr.d.aq t4, (t6)");
  check(
      width::w64, [](encoder &e) { e.store_conditional(access::s32, true, reg::t3, reg::a1, reg::t6); }, "2faebf1a",
      "sc.w.rl t3, a1, (t6)");
  check(
      width::w64, [](encoder &e) { e.store_conditional(access::w64, false, reg::t3, reg::a1, reg::t6); }, "2fbebf18",
      "sc.d t3, a1, (t6)");
  check(width::w64, [](encoder &e) { e.fence(2, 3); }, "0f003002", "fence r, rw");
  check(width::w64, [](encoder &e) { e.fence(3, 1); }, "0f001003", "fence rw, w");
  check(width::w64, [](encoder &e) { e.fence(3, 3); }, "0f003003", "fence rw, rw");
  check(width::w64, [](encoder &e) { e.fence_tso(); }, "0f003083", "fence.tso");
}

} // namespace
