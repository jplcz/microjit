// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file encoder.hpp
 * @brief Machine code for x86-64: one member function per instruction form.
 *
 * It runs on any host. The code is position independent: it refers only to itself, through labels. Destinations come
 * first, as in Intel's manuals.
 *
 * @code
 * encoder e(alloc);
 * const label done = e.new_label();
 * e.alu(alu_op::cmp, width::w32, reg::rdi, 10);
 * e.jump_if(cond::below, done);
 * e.move_immediate(reg::rdi, 10);
 * e.bind(done);
 * ...
 * RELOCO_RETURN_IF_ERROR(e.try_finish());   // the first thing that went wrong, if anything did
 * place(e.code());
 * @endcode
 */

#include <microjit/detail/compat.hpp>

#include <reloco/allocator.hpp>
#include <reloco/error.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/span.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>
#include <utility>

namespace microjit::arch::x86_64 {

enum class reg : std::uint8_t { rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi, r8, r9, r10, r11, r12, r13, r14, r15 };

/** @brief Operand size. Writing 32 bits of a register clears the upper half; writing 8 or 16 leaves the rest. */
enum class width : std::uint8_t { w8, w16, w32, w64 };

/** @brief The two-operand group; the values are Intel's. */
enum class alu_op : std::uint8_t { add, or_, adc, sbb, and_, sub, xor_, cmp };
enum class shift_op : std::uint8_t { rol = 0, ror = 1, shl = 4, shr = 5, sar = 7 };
/** @brief One operand; the last four use rdx:rax (ah:al for 8 bits). */
enum class unary_op : std::uint8_t { not_ = 2, neg = 3, mul = 4, imul = 5, div = 6, idiv = 7 };
/** @brief `popcnt`, `tzcnt` and `lzcnt` need CPU features: older CPUs run the last two as `bsf` and `bsr`. */
enum class bit_op : std::uint8_t { popcnt, tzcnt, lzcnt, bsf, bsr };

/** @brief Condition codes; the values are Intel's. The lowest bit negates. */
enum class cond : std::uint8_t {
  overflow,
  no_overflow,
  below, ///< Unsigned. Also: carry.
  above_equal,
  equal,
  not_equal,
  below_equal,
  above,
  negative,
  not_negative,
  parity,
  no_parity,
  less, ///< Signed.
  greater_equal,
  less_equal,
  greater,
};

[[nodiscard]] constexpr cond negate(cond c) noexcept { return static_cast<cond>(static_cast<unsigned>(c) ^ 1U); }

/** @brief `[base + index * 2^shift + offset]`. `rsp` as the index means that there is none. */
struct memory {
  reg base = reg::rax;
  std::int32_t offset = 0;
  reg index = reg::rsp;
  std::uint8_t shift = 0;
};

/** @brief A position in the code, to jump to. It belongs to one encoder. */
struct label {
  std::uint32_t index = ~std::uint32_t{0};
};

class RELOCO_OWNER encoder {
public:
  explicit encoder(reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : code_(alloc), labels_(alloc), fixups_(alloc) {}

  // --- Moves. `move` of 32 bits clears the upper half. ---

  void move(width w, reg to, reg from) noexcept { rr(w == width::w64 ? w : width::w32, 0x89, to, from); }
  /** @brief All 64 bits, in the shortest way that leaves the flags alone. */
  MICROJIT_API void move_immediate(reg to, std::uint64_t n) noexcept;
  /** @brief All 64 bits, always in 10 bytes, of which the last 8 are @p n: for addresses that are filled in later. */
  MICROJIT_API void move_address(reg to, std::uint64_t n) noexcept;
  /** @brief Loads and extends to 64 bits with zeros. */
  MICROJIT_API void load(width w, reg to, memory from) noexcept;
  void store(width w, memory to, reg from) noexcept { rm(w, sized(w, 0x88), from, to); }
  /** @brief Stores the low bits of @p n; for 64 bits, its sign extension. */
  MICROJIT_API void store_immediate(width w, memory to, std::int32_t n) noexcept;
  void load_address(width w, reg to, memory from) noexcept { rm(w, 0x8D, to, from); }
  /** @brief The address after this instruction plus @p offset. */
  MICROJIT_API void load_address_after(reg to, std::int32_t offset) noexcept;
  void exchange(width w, reg a, reg b) noexcept { rr(w, sized(w, 0x86), a, b); }
  /** @brief The lowest @p from bits of @p source, extended to 64 bits with zeros. */
  MICROJIT_API void zero_extend(width from, reg to, reg source) noexcept;
  /** @brief The lowest @p from bits of @p source, sign-extended to @p to_width, which is 32 or 64 bits and larger. */
  MICROJIT_API void sign_extend(width from, width to_width, reg to, reg source) noexcept;
  void push(reg r) noexcept { short_form(0x50, width::w32, r); }
  void pop(reg r) noexcept { short_form(0x58, width::w32, r); }

  // --- Atomics. `exchange` with memory is always one; the others need `lock` before them ---

  void lock() noexcept { put(0xF0); }
  void exchange(width w, memory at, reg r) noexcept { rm(w, sized(w, 0x86), r, at); }
  /** @brief Adds @p r to the memory, and gives it what was there. */
  void exchange_add(width w, memory at, reg r) noexcept { rm(w, sized(w, 0x0FC0), r, at); }
  /** @brief Stores @p r if the memory is as rax, and sets the condition `equal`. If not, rax becomes what is there. */
  void compare_exchange(width w, memory at, reg r) noexcept { rm(w, sized(w, 0x0FB0), r, at); }
  /** @brief `mfence` */
  void fence() noexcept {
    opcode(0x0FAE);
    put(0xF0);
  }

  // --- Arithmetic ---

  void alu(alu_op op, width w, reg to, reg from) noexcept { rr(w, sized(w, group(op)), to, from); }
  void alu(alu_op op, width w, reg to, memory from) noexcept { rm(w, sized(w, group(op) | 2U), to, from); }
  void alu(alu_op op, width w, memory to, reg from) noexcept { rm(w, sized(w, group(op)), from, to); }
  /** @brief With the low bits of @p n; for 64 bits, its sign extension. */
  MICROJIT_API void alu(alu_op op, width w, reg to, std::int32_t n) noexcept;
  MICROJIT_API void alu(alu_op op, width w, memory to, std::int32_t n) noexcept;
  void test(width w, reg a, reg b) noexcept { rr(w, sized(w, 0x84), a, b); }
  MICROJIT_API void test(width w, reg a, std::int32_t n) noexcept;
  void unary(unary_op op, width w, reg r) noexcept { digit(w, sized(w, 0xF6), static_cast<unsigned>(op), r); }
  /** @brief The low half of the product. Not for 8 bits. */
  void multiply(width w, reg to, reg from) noexcept { rr(w, 0x0FAF, from, to); }
  MICROJIT_API void multiply(width w, reg to, reg from, std::int32_t n) noexcept;
  /** @brief Fills rdx (edx) with the sign of rax (eax), as `idiv` needs it. For 32 and 64 bits. */
  MICROJIT_API void sign_fill(width w) noexcept;
  MICROJIT_API void shift(shift_op op, width w, reg r, std::uint8_t amount) noexcept;
  /** @brief By `cl`, modulo 32, or 64 for 64 bits. */
  void shift_by_cl(shift_op op, width w, reg r) noexcept { digit(w, sized(w, 0xD2), static_cast<unsigned>(op), r); }
  /** @brief Not for 8 bits. */
  MICROJIT_API void bits(bit_op op, width w, reg to, reg from) noexcept;
  /** @brief For 32 and 64 bits. */
  void swap_bytes(width w, reg r) noexcept { short_form(0x0FC8, w, r); }
  /** @brief Sets the lowest 8 bits to 0 or 1. */
  void set_if(cond c, reg to) noexcept { digit(width::w8, 0x0F90U + static_cast<unsigned>(c), 0, to); }
  /** @brief Not for 8 bits. With 32 bits, the upper half is cleared even if @p c does not hold. */
  void move_if(cond c, width w, reg to, reg from) noexcept { rr(w, 0x0F40U + static_cast<unsigned>(c), from, to); }

  // --- Control ---

  [[nodiscard]] MICROJIT_API label new_label() noexcept;
  /** @brief Puts @p l here. Once for each label. */
  MICROJIT_API void bind(label l) noexcept;
  void jump(label l) noexcept { branch(0xEB, 0xE9, l); }
  void jump_if(cond c, label l) noexcept {
    branch(0x70U + static_cast<unsigned>(c), 0x0F80U + static_cast<unsigned>(c), l);
  }
  void call(label l) noexcept { branch(0, 0xE8, l); }
  void jump(reg to) noexcept { digit(width::w32, 0xFF, 4, to); }
  void call(reg to) noexcept { digit(width::w32, 0xFF, 2, to); }
  void ret() noexcept { put(0xC3); }
  /** @brief `ud2`, an instruction that faults. */
  void trap() noexcept { opcode(0x0F0B); }

  /** @brief Fills up to a multiple of @p size, a power of two, with instructions that trap. */
  MICROJIT_API void align(std::size_t size) noexcept;
  [[nodiscard]] std::size_t size() const noexcept { return code_.size(); }

  /** @brief Resolves the jumps. An error if memory has run out before, or a label that is used was never bound. */
  [[nodiscard]] MICROJIT_API reloco::result<void> try_finish() noexcept;
  /** @brief Where @p l is, or a number greater than any code if it is not bound. */
  [[nodiscard]] std::uint32_t position(label l) const noexcept { return labels_[l.index]; }
  /** @brief Hands over the code. The encoder is only good for being destroyed then. */
  [[nodiscard]] reloco::vector<std::uint8_t> take() noexcept {
    reloco::vector<std::uint8_t> taken(code_.get_allocator());
    std::swap(taken, code_);
    return taken;
  }
  [[nodiscard]] reloco::span<const std::uint8_t> code() const noexcept RELOCO_LIFETIMEBOUND { return code_; }

private:
  static constexpr std::uint32_t unbound = ~std::uint32_t{0};
  static constexpr std::size_t most_code = std::size_t{1} << 30U; ///< So that every distance fits 32 bits.

  struct fixup {
    std::uint32_t at = 0; ///< Of the 32 bits to fill in.
    label to{};
  };
  /** @brief What the bits of a REX prefix are made of. */
  struct extension {
    reg r = reg::rax;
    reg x = reg::rax;
    reg b = reg::rax;
    bool low_byte = false; ///< An operand is a byte of a register, which may be one that needs the prefix.
  };

  [[nodiscard]] static constexpr unsigned number(reg r) noexcept { return static_cast<unsigned>(r); }
  [[nodiscard]] static constexpr unsigned group(alu_op op) noexcept { return static_cast<unsigned>(op) * 8U; }
  /** @brief Most opcodes for 8 bits have a neighbour for the other sizes. */
  [[nodiscard]] static constexpr unsigned sized(width w, unsigned op) noexcept { return w == width::w8 ? op : op + 1U; }

  MICROJIT_API void put(unsigned byte) noexcept;
  MICROJIT_API void put32(std::uint32_t n) noexcept;
  MICROJIT_API void put_sized(width w, std::int32_t n) noexcept;
  void opcode(unsigned op) noexcept {
    if (op > 0xFFU) {
      put(op >> 8U);
    }
    put(op & 0xFFU);
  }
  MICROJIT_API void prefixes(width w, const extension &e) noexcept;
  MICROJIT_API void address(unsigned field, memory m) noexcept;

  /** @brief `op`, with @p rm in the r/m field and @p field in the other. */
  MICROJIT_API void rr(width w, unsigned op, reg rm, reg field) noexcept;
  MICROJIT_API void rm(width w, unsigned op, reg field, memory m) noexcept;
  /** @brief `op`, whose other field is a part of the opcode. */
  MICROJIT_API void digit(width w, unsigned op, unsigned field, reg rm) noexcept;
  MICROJIT_API void digit(width w, unsigned op, unsigned field, memory m) noexcept;
  /** @brief `op`, with the register in its lowest bits. */
  MICROJIT_API void short_form(unsigned op, width w, reg r) noexcept;
  /** @brief A jump to @p l, with 8 bits of distance if it has the form @p near and is known to be close. */
  MICROJIT_API void branch(unsigned near, unsigned far, label l) noexcept;

  reloco::vector<std::uint8_t> code_;
  reloco::vector<std::uint32_t> labels_; ///< Where each is.
  reloco::vector<fixup> fixups_;
  bool failed_ = false; ///< No memory for the code, or too much of it.
};

#if MICROJIT_SHARED_PROVIDE_DEFINITIONS
#include "encoder.ipp"
#endif

} // namespace microjit::arch::x86_64
