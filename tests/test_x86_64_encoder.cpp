// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <microjit/arch/x86_64/encoder.hpp>

#include <reloco/default_allocator.hpp>
#include <reloco/error.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace {

using namespace microjit::arch::x86_64;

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

class X86Encoder : public ::testing::Test {};

// The expected bytes are those of LLVM's assembler.
TEST_F(X86Encoder, Instructions) {
  {
    encoder e = fresh();
    e.move(width::w32, reg::rax, reg::r9);
    EXPECT_EQ(hex(e), "4489c8") << "mov eax, r9d";
  }
  {
    encoder e = fresh();
    e.move(width::w64, reg::r12, reg::rsp);
    EXPECT_EQ(hex(e), "4989e4") << "mov r12, rsp";
  }
  {
    encoder e = fresh();
    e.move_immediate(reg::r10, 0xFFFFFFFFU);
    EXPECT_EQ(hex(e), "41baffffffff") << "mov r10d, 4294967295";
  }
  {
    encoder e = fresh();
    e.move_immediate(reg::rax, ~std::uint64_t{1});
    EXPECT_EQ(hex(e), "48c7c0feffffff") << "mov rax, -2";
  }
  {
    encoder e = fresh();
    e.move_immediate(reg::rdi, 0x0123456789ABCDEFU);
    EXPECT_EQ(hex(e), "48bfefcdab8967452301") << "movabs rdi, 81985529216486895";
  }
  {
    encoder e = fresh();
    e.load(width::w8, reg::rsi, memory{reg::rbp});
    EXPECT_EQ(hex(e), "0fb67500") << "movzx esi, byte ptr [rbp]";
  }
  {
    encoder e = fresh();
    e.load(width::w16, reg::r8, memory{reg::rsp, 6});
    EXPECT_EQ(hex(e), "440fb7442406") << "movzx r8d, word ptr [rsp + 6]";
  }
  {
    encoder e = fresh();
    e.load(width::w32, reg::rcx, memory{reg::r13, -128, reg::r12, 2});
    EXPECT_EQ(hex(e), "438b4ca580") << "mov ecx, dword ptr [r13 + 4*r12 - 128]";
  }
  {
    encoder e = fresh();
    e.load(width::w64, reg::rcx, memory{reg::r12, 128});
    EXPECT_EQ(hex(e), "498b8c2480000000") << "mov rcx, qword ptr [r12 + 128]";
  }
  {
    encoder e = fresh();
    e.store(width::w8, memory{reg::rdi}, reg::rsi);
    EXPECT_EQ(hex(e), "408837") << "mov byte ptr [rdi], sil";
  }
  {
    encoder e = fresh();
    e.store(width::w16, memory{reg::rdi}, reg::r14);
    EXPECT_EQ(hex(e), "66448937") << "mov word ptr [rdi], r14w";
  }
  {
    encoder e = fresh();
    e.store_immediate(width::w16, memory{reg::rax}, 0x1234);
    EXPECT_EQ(hex(e), "66c7003412") << "mov word ptr [rax], 4660";
  }
  {
    encoder e = fresh();
    e.store_immediate(width::w64, memory{reg::r8, 8}, -1);
    EXPECT_EQ(hex(e), "49c74008ffffffff") << "mov qword ptr [r8 + 8], -1";
  }
  {
    encoder e = fresh();
    e.load_address(width::w64, reg::rax, memory{reg::rcx, 1000, reg::rdx, 3});
    EXPECT_EQ(hex(e), "488d84d1e8030000") << "lea rax, [rcx + 8*rdx + 1000]";
  }
  {
    encoder e = fresh();
    e.load_address_after(reg::rcx, 16);
    e.load_address_after(reg::r9, -2);
    EXPECT_EQ(hex(e), "488d0d10000000"
                      "4c8d0dfeffffff")
        << "lea rcx, [rip + 16]; lea r9, [rip - 2]";
  }
  {
    encoder e = fresh();
    e.zero_extend(width::w8, reg::rax, reg::rdi);
    EXPECT_EQ(hex(e), "400fb6c7") << "movzx eax, dil";
  }
  {
    encoder e = fresh();
    e.zero_extend(width::w16, reg::r9, reg::rcx);
    EXPECT_EQ(hex(e), "440fb7c9") << "movzx r9d, cx";
  }
  {
    encoder e = fresh();
    e.sign_extend(width::w8, width::w64, reg::rax, reg::rbp);
    EXPECT_EQ(hex(e), "480fbec5") << "movsx rax, bpl";
  }
  {
    encoder e = fresh();
    e.sign_extend(width::w16, width::w32, reg::rdx, reg::r11);
    EXPECT_EQ(hex(e), "410fbfd3") << "movsx edx, r11w";
  }
  {
    encoder e = fresh();
    e.sign_extend(width::w32, width::w64, reg::rdx, reg::rax);
    EXPECT_EQ(hex(e), "4863d0") << "movsxd rdx, eax";
  }
  {
    encoder e = fresh();
    e.push(reg::r15);
    EXPECT_EQ(hex(e), "4157") << "push r15";
  }
  {
    encoder e = fresh();
    e.pop(reg::rbx);
    EXPECT_EQ(hex(e), "5b") << "pop rbx";
  }
  {
    encoder e = fresh();
    e.alu(alu_op::add, width::w8, reg::rax, reg::rsi);
    EXPECT_EQ(hex(e), "4000f0") << "add al, sil";
  }
  {
    encoder e = fresh();
    e.alu(alu_op::adc, width::w64, reg::r8, reg::rdx);
    EXPECT_EQ(hex(e), "4911d0") << "adc r8, rdx";
  }
  {
    encoder e = fresh();
    e.alu(alu_op::sub, width::w32, reg::rdx, memory{reg::rdi, 40});
    EXPECT_EQ(hex(e), "2b5728") << "sub edx, dword ptr [rdi + 40]";
  }
  {
    encoder e = fresh();
    e.alu(alu_op::xor_, width::w32, memory{reg::rdi, 40}, reg::r9);
    EXPECT_EQ(hex(e), "44314f28") << "xor dword ptr [rdi + 40], r9d";
  }
  {
    encoder e = fresh();
    e.alu(alu_op::and_, width::w32, reg::rcx, -16);
    EXPECT_EQ(hex(e), "83e1f0") << "and ecx, -16";
  }
  {
    encoder e = fresh();
    e.alu(alu_op::cmp, width::w64, reg::r11, 100000);
    EXPECT_EQ(hex(e), "4981fba0860100") << "cmp r11, 100000";
  }
  {
    encoder e = fresh();
    e.alu(alu_op::or_, width::w32, memory{reg::rbx}, 1);
    EXPECT_EQ(hex(e), "830b01") << "or dword ptr [rbx], 1";
  }
  {
    encoder e = fresh();
    e.test(width::w8, reg::rsp, reg::rsp);
    EXPECT_EQ(hex(e), "4084e4") << "test spl, spl";
  }
  {
    encoder e = fresh();
    e.test(width::w32, reg::rdi, 3);
    EXPECT_EQ(hex(e), "f7c703000000") << "test edi, 3";
  }
  {
    encoder e = fresh();
    e.unary(unary_op::neg, width::w16, reg::r10);
    EXPECT_EQ(hex(e), "6641f7da") << "neg r10w";
  }
  {
    encoder e = fresh();
    e.unary(unary_op::div, width::w64, reg::rcx);
    EXPECT_EQ(hex(e), "48f7f1") << "div rcx";
  }
  {
    encoder e = fresh();
    e.multiply(width::w32, reg::r9, reg::rax);
    EXPECT_EQ(hex(e), "440fafc8") << "imul r9d, eax";
  }
  {
    encoder e = fresh();
    e.multiply(width::w64, reg::rsi, reg::r8, 1000);
    EXPECT_EQ(hex(e), "4969f0e8030000") << "imul rsi, r8, 1000";
  }
  {
    encoder e = fresh();
    e.sign_fill(width::w32);
    EXPECT_EQ(hex(e), "99") << "cdq";
  }
  {
    encoder e = fresh();
    e.sign_fill(width::w64);
    EXPECT_EQ(hex(e), "4899") << "cqo";
  }
  {
    encoder e = fresh();
    e.shift(shift_op::sar, width::w32, reg::r13, 31);
    EXPECT_EQ(hex(e), "41c1fd1f") << "sar r13d, 31";
  }
  {
    encoder e = fresh();
    e.shift_by_cl(shift_op::rol, width::w16, reg::rbx);
    EXPECT_EQ(hex(e), "66d3c3") << "rol bx, cl";
  }
  {
    encoder e = fresh();
    e.bits(bit_op::popcnt, width::w64, reg::rax, reg::r12);
    EXPECT_EQ(hex(e), "f3490fb8c4") << "popcnt rax, r12";
  }
  {
    encoder e = fresh();
    e.bits(bit_op::lzcnt, width::w32, reg::r9, reg::rcx);
    EXPECT_EQ(hex(e), "f3440fbdc9") << "lzcnt r9d, ecx";
  }
  {
    encoder e = fresh();
    e.bits(bit_op::bsr, width::w32, reg::rdx, reg::rsi);
    EXPECT_EQ(hex(e), "0fbdd6") << "bsr edx, esi";
  }
  {
    encoder e = fresh();
    e.swap_bytes(width::w64, reg::r14);
    EXPECT_EQ(hex(e), "490fce") << "bswap r14";
  }
  {
    encoder e = fresh();
    e.set_if(cond::below, reg::rdi);
    EXPECT_EQ(hex(e), "400f92c7") << "setb dil";
  }
  {
    encoder e = fresh();
    e.move_if(cond::greater_equal, width::w32, reg::r8, reg::r9);
    EXPECT_EQ(hex(e), "450f4dc1") << "cmovge r8d, r9d";
  }
  {
    encoder e = fresh();
    e.jump(reg::r11);
    EXPECT_EQ(hex(e), "41ffe3") << "jmp r11";
  }
  {
    encoder e = fresh();
    e.call(reg::rax);
    EXPECT_EQ(hex(e), "ffd0") << "call rax";
  }
  {
    encoder e = fresh();
    e.ret();
    EXPECT_EQ(hex(e), "c3") << "ret";
  }
  {
    encoder e = fresh();
    e.trap();
    EXPECT_EQ(hex(e), "0f0b") << "ud2";
  }
}

TEST_F(X86Encoder, JumpsInBothDirections) {
  encoder e = fresh();
  const label top = e.new_label();
  const label end = e.new_label();
  e.bind(top);
  e.jump_if(cond::equal, end);
  e.jump(top);
  e.call(top);
  e.jump(end);
  e.bind(end);
  e.ret();
  ASSERT_TRUE(e.try_finish().has_value());
  EXPECT_EQ(hex(e), "0f840c000000"
                    "ebf8"
                    "e8f3ffffff"
                    "e900000000"
                    "c3");
}

// A jump back has 8 bits as long as they reach: 126 bytes and the 2 of the jump itself.
TEST_F(X86Encoder, ShortestJumpBack) {
  for (const std::size_t distance : {std::size_t{126}, std::size_t{127}}) {
    encoder e = fresh();
    const label top = e.new_label();
    e.bind(top);
    for (std::size_t i = 0; i < distance; ++i) {
      e.ret();
    }
    e.jump_if(cond::not_equal, top);
    ASSERT_TRUE(e.try_finish().has_value());
    EXPECT_EQ(hex(e).substr(2U * distance), distance == 126 ? "7580" : "0f857bffffff");
  }
}

TEST_F(X86Encoder, RefusesUnboundLabel) {
  encoder e = fresh();
  const label nowhere = e.new_label();
  e.jump(nowhere);
  const auto done = e.try_finish();
  ASSERT_FALSE(done.has_value());
  EXPECT_EQ(done.error(), reloco::error::invalid_argument);
}

TEST_F(X86Encoder, Atomics) {
  {
    encoder e = fresh();
    e.exchange(width::w8, memory{reg::rcx, 8}, reg::rsi);
    EXPECT_EQ(hex(e), "40867108") << "xchg byte ptr [rcx + 8], sil";
  }
  {
    encoder e = fresh();
    e.exchange(width::w16, memory{reg::rcx, 8}, reg::rdx);
    EXPECT_EQ(hex(e), "66875108") << "xchg word ptr [rcx + 8], dx";
  }
  {
    encoder e = fresh();
    e.exchange(width::w32, memory{reg::rcx, 8}, reg::r9);
    EXPECT_EQ(hex(e), "44874908") << "xchg dword ptr [rcx + 8], r9d";
  }
  {
    encoder e = fresh();
    e.exchange(width::w64, memory{reg::rcx, 8}, reg::rdx);
    EXPECT_EQ(hex(e), "48875108") << "xchg qword ptr [rcx + 8], rdx";
  }
  {
    encoder e = fresh();
    e.exchange_add(width::w8, memory{reg::rcx, 8}, reg::rdx);
    EXPECT_EQ(hex(e), "0fc05108") << "xadd byte ptr [rcx + 8], dl";
  }
  {
    encoder e = fresh();
    e.exchange_add(width::w64, memory{reg::rcx, 8}, reg::r8);
    EXPECT_EQ(hex(e), "4c0fc14108") << "xadd qword ptr [rcx + 8], r8";
  }
  {
    encoder e = fresh();
    e.compare_exchange(width::w8, memory{reg::rcx, 8}, reg::rdi);
    EXPECT_EQ(hex(e), "400fb07908") << "cmpxchg byte ptr [rcx + 8], dil";
  }
  {
    encoder e = fresh();
    e.compare_exchange(width::w16, memory{reg::rcx, 8}, reg::rdx);
    EXPECT_EQ(hex(e), "660fb15108") << "cmpxchg word ptr [rcx + 8], dx";
  }
  {
    encoder e = fresh();
    e.compare_exchange(width::w32, memory{reg::rcx, 8}, reg::rdx);
    EXPECT_EQ(hex(e), "0fb15108") << "cmpxchg dword ptr [rcx + 8], edx";
  }
  {
    encoder e = fresh();
    e.compare_exchange(width::w64, memory{reg::rcx, 8}, reg::r15);
    EXPECT_EQ(hex(e), "4c0fb17908") << "cmpxchg qword ptr [rcx + 8], r15";
  }
  {
    encoder e = fresh();
    e.lock();
    EXPECT_EQ(hex(e), "f0") << "lock";
  }
  {
    encoder e = fresh();
    e.fence();
    EXPECT_EQ(hex(e), "0faef0") << "mfence";
  }
}

} // namespace
