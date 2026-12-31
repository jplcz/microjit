// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file encoder.hpp
 * @brief Machine code for Cortex-M from Armv7-M on (Thumb-2): one member function per operation.
 *
 * It runs on any host. The code is position independent: it refers only to itself, through labels. Destinations come
 * first, as in Arm's manuals. Each operation has the shortest encoding that its operands and @ref flags allow, 16 or
 * 32 bits.
 *
 * @code
 * encoder e(alloc);
 * const label done = e.new_label();
 * e.compare(reg::r0, 10);
 * e.jump_if(cond::below, done);
 * e.move_immediate(reg::r0, 10, flags::any);
 * e.bind(done);
 * ...
 * RELOCO_RETURN_IF_ERROR(e.try_finish());   // the first thing that went wrong, if anything did
 * place(e.code());
 * @endcode
 */

#include <microjit/detail/compat.hpp>

#include <reloco/allocator.hpp>
#include <reloco/bit_ops.hpp>
#include <reloco/error.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/optional.hpp>
#include <reloco/span.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>
#include <utility>

namespace microjit::arch::thumb {

enum class reg : std::uint8_t { r0, r1, r2, r3, r4, r5, r6, r7, r8, r9, r10, r11, r12, sp, lr, pc };

/** @brief What an operation does to the flags. Most of those with 16 bits set them, except in an `if_then`. */
enum class flags : std::uint8_t {
  keep, ///< Later instructions need the flags from before.
  any,  ///< Nothing needs them: whatever is shorter.
  set,  ///< Later instructions need those of this one.
};

/** @brief With two operands; the values are Arm's. */
enum class alu_op : std::uint8_t {
  and_ = 0,
  bic = 1,
  orr = 2,
  orn = 3,
  eor = 4,
  add = 8,
  adc = 10,
  sbc = 11,
  sub = 13,
  rsb = 14, ///< The second operand minus the first.
};
enum class shift_op : std::uint8_t { lsl, lsr, asr, ror };
/** @brief The results are the lower and the upper half of 64 bits. The last two add to what is there. */
enum class long_op : std::uint8_t { smull = 0x80, umull = 0xA0, smlal = 0xC0, umlal = 0xE0 };
enum class bit_op : std::uint8_t { rev = 0x90, rev16 = 0x91, rbit = 0x92, clz = 0xB0 };
/** @brief What a load or store moves. The signed ones are only for loads. */
enum class access : std::uint8_t { u8 = 0, u16 = 1, w32 = 2, s8 = 8, s16 = 9 };

/** @brief Condition codes; the values are Arm's. The lowest bit negates. */
enum class cond : std::uint8_t {
  equal,
  not_equal,
  above_equal, ///< Unsigned. Also: carry.
  below,
  negative,
  not_negative,
  overflow,
  no_overflow,
  above,
  below_equal,
  greater_equal, ///< Signed.
  less,
  greater,
  less_equal,
};

[[nodiscard]] constexpr cond negate(cond c) noexcept { return static_cast<cond>(static_cast<unsigned>(c) ^ 1U); }

/** @brief A register, shifted by less than 32 bits. By 0 is only possible with `lsl`. */
struct shifted {
  reg r = reg::r0;
  shift_op by = shift_op::lsl;
  std::uint8_t amount = 0;
};

/** @brief A set of registers. */
struct reg_list {
  std::uint16_t bits = 0;

  [[nodiscard]] constexpr reg_list with(reg r) const noexcept {
    return reg_list{static_cast<std::uint16_t>(bits | 1U << static_cast<unsigned>(r))};
  }
  [[nodiscard]] constexpr bool has(reg r) const noexcept { return ((bits >> static_cast<unsigned>(r)) & 1U) != 0U; }
  [[nodiscard]] constexpr bool empty() const noexcept { return bits == 0U; }
};

/** @brief A position in the code, to jump to or load from. It belongs to one encoder. */
struct label {
  std::uint32_t index = ~std::uint32_t{0};
};

/** @brief The 12 bits that stand for @p n as an operand of `alu`, `compare` and others; empty if there are none. */
[[nodiscard]] MICROJIT_API reloco::optional<std::uint32_t> immediate(std::uint32_t n) noexcept;
/** @brief `alu` can add or subtract @p n, and set the flags. It does the opposite with -@p n where that is better. */
[[nodiscard]] inline bool can_add_and_set(std::uint32_t n) noexcept { return immediate(n) || immediate(0U - n); }
/** @brief The same without the flags. */
[[nodiscard]] inline bool can_add(std::uint32_t n) noexcept {
  return n < 4096U || 0U - n < 4096U || can_add_and_set(n);
}
/** @brief Loads and stores reach @p offset from their base. */
[[nodiscard]] constexpr bool reaches(std::int32_t offset) noexcept { return offset > -256 && offset < 4096; }
/** @brief `load_pair` and `store_pair` reach @p offset from their base. */
[[nodiscard]] constexpr bool pair_reaches(std::int32_t offset) noexcept {
  return offset >= -1020 && offset <= 1020 && offset % 4 == 0;
}

class RELOCO_OWNER encoder {
public:
  explicit encoder(reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : code_(alloc), labels_(alloc), fixups_(alloc) {}

  // --- Moves ---

  /** @brief Leaves the flags alone. */
  MICROJIT_API void move(reg to, reg from) noexcept;
  /** @brief Any number, in up to 8 bytes; @p f must not be `set`. In an `if_then`, it may be two instructions. */
  MICROJIT_API void move_immediate(reg to, std::uint32_t n, flags f) noexcept;
  /** @brief The word at @p from, which must come later, in a distance of less than 4 KiB. */
  MICROJIT_API void load_word(reg to, label from) noexcept;
  /** @brief The address of this instruction plus @p bytes, from 4 up to 2048. */
  MICROJIT_API void address_after(reg to, std::uint32_t bytes) noexcept;
  /** @brief All bits turned around. */
  MICROJIT_API void invert(flags f, reg to, shifted from) noexcept;

  // --- Arithmetic. sp only as the destination or first operand of `add` and `sub`; pc never. ---

  MICROJIT_API void alu(alu_op op, flags f, reg to, reg a, shifted b) noexcept;
  void alu(alu_op op, flags f, reg to, reg a, reg b) noexcept { alu(op, f, to, a, shifted{b}); }
  /** @brief @p n must have an `immediate`; for `add` and `sub`, see `can_add`. */
  MICROJIT_API void alu(alu_op op, flags f, reg to, reg a, std::uint32_t n) noexcept;
  MICROJIT_API void compare(reg a, shifted b) noexcept;
  void compare(reg a, reg b) noexcept { compare(a, shifted{b}); }
  /** @brief With a number that has an `immediate`, or whose negative has one. */
  MICROJIT_API void compare(reg a, std::uint32_t n) noexcept;
  /** @brief The flags of `a & b`. */
  MICROJIT_API void test(reg a, reg b) noexcept;
  void test(reg a, std::uint32_t n) noexcept { modified(0xF010, a, reg::pc, n); }
  /** @brief By less than 32, and not by 0 except with `lsl`. */
  MICROJIT_API void shift(shift_op op, flags f, reg to, reg from, std::uint8_t amount) noexcept;
  /** @brief By the lowest 8 bits of @p amount. From 32 on nothing of @p from is left, except with `ror`. */
  MICROJIT_API void shift(shift_op op, flags f, reg to, reg from, reg amount) noexcept;
  /** @brief The lower half of the product; @p f must not be `set`. */
  MICROJIT_API void multiply(flags f, reg to, reg a, reg b) noexcept;
  /** @brief `c + a * b` */
  void multiply_add(reg to, reg a, reg b, reg c) noexcept { three(0xFB00, a, number(c) << 12U, to, b); }
  /** @brief `c - a * b` */
  void multiply_subtract(reg to, reg a, reg b, reg c) noexcept { three(0xFB00, a, number(c) << 12U | 0x10U, to, b); }
  void multiply_long(long_op op, reg low, reg high, reg a, reg b) noexcept {
    three(0xFB00U | static_cast<unsigned>(op), a, number(low) << 12U, high, b);
  }
  /** @brief Rounds towards 0. By 0 gives 0, unless the system has it fault. */
  void divide(bool is_signed, reg to, reg a, reg b) noexcept { three(is_signed ? 0xFB90U : 0xFBB0U, a, 0xF0F0, to, b); }
  MICROJIT_API void bits(bit_op op, reg to, reg from) noexcept;
  /** @brief The lowest 8 or 16 bits of @p from, extended to 32. */
  MICROJIT_API void extend(access how, reg to, reg from) noexcept;
  /** @brief @p count bits from bit @p first on, extended to 32. */
  MICROJIT_API void extract(bool is_signed, reg to, reg from, unsigned first, unsigned count) noexcept;
  /** @brief Replaces @p count bits of @p to, from bit @p first on, by the lowest of @p from. */
  MICROJIT_API void insert(reg to, reg from, unsigned first, unsigned count) noexcept;

  // --- Memory ---

  /** @brief At `base + offset`, which it must reach. */
  void load(access how, reg to, reg base, std::int32_t offset) noexcept { at_offset(how, true, to, base, offset); }
  void store(access how, reg from, reg base, std::int32_t offset) noexcept {
    at_offset(how, false, from, base, offset);
  }
  /** @brief At `base + (index << shift)`; the shift is at most 3. */
  void load(access how, reg to, reg base, reg index, std::uint8_t shift) noexcept {
    at_index(how, true, to, base, index, shift);
  }
  void store(access how, reg from, reg base, reg index, std::uint8_t shift) noexcept {
    at_index(how, false, from, base, index, shift);
  }
  /** @brief Two words, at an address that is a multiple of 4. */
  void load_pair(reg first, reg second, reg base, std::int32_t offset) noexcept {
    pair(0xE850, first, second, base, offset);
  }
  void store_pair(reg first, reg second, reg base, std::int32_t offset) noexcept {
    pair(0xE840, first, second, base, offset);
  }
  /** @brief For atomics, at a multiple of the size: `store_exclusive` stores only if nothing else has meanwhile. */
  void load_exclusive(access how, reg to, reg base) noexcept {
    const unsigned size = static_cast<unsigned>(how) & 3U;
    put32(size == 2U ? 0xE850U | number(base) : 0xE8D0U | number(base),
          number(to) << 12U | (size == 2U ? 0xF00U : 0xF4FU | size << 4U));
  }
  /** @brief @p failed becomes 0 if it was stored, and else 1. It is another register than the others. */
  void store_exclusive(access how, reg failed, reg from, reg base) noexcept {
    const unsigned size = static_cast<unsigned>(how) & 3U;
    put32(size == 2U ? 0xE840U | number(base) : 0xE8C0U | number(base),
          number(from) << 12U | (size == 2U ? number(failed) << 8U : 0xF40U | size << 4U | number(failed)));
  }
  /** @brief `dmb ish` */
  void barrier() noexcept { put32(0xF3BF, 0x8F5B); }
  /** @brief Any of r0 to r12, and lr. */
  MICROJIT_API void push(reg_list list) noexcept;
  /** @brief Any of r0 to r12, and lr or pc. Popping pc returns. */
  MICROJIT_API void pop(reg_list list) noexcept;

  // --- Control ---

  /** @brief The next @p then instructions run if @p c holds, and the @p otherwise after them if not: 4 at most. */
  MICROJIT_API void if_then(cond c, unsigned then = 1, unsigned otherwise = 0) noexcept;

  [[nodiscard]] MICROJIT_API label new_label() noexcept;
  /** @brief Puts @p l here. Once for each label. */
  MICROJIT_API void bind(label l) noexcept;
  void jump(label l) noexcept { branch(fixup::kind::jump, 0, l); }
  /** @brief The same, always in 4 bytes. */
  void jump_long(label l) noexcept { branch(fixup::kind::jump, 0, l, true); }
  /** @brief Within 1 MiB. */
  void jump_if(cond c, label l) noexcept { branch(fixup::kind::conditional, static_cast<unsigned>(c), l); }
  void call(label l) noexcept { branch(fixup::kind::call, 0, l); }
  /** @brief The lowest bit of the address must be 1, as for `call`. */
  void jump(reg to) noexcept { put16(0x4700U | number(to) << 3U); }
  void call(reg to) noexcept { put16(0x4780U | number(to) << 3U); }
  /** @brief An instruction that faults. */
  void trap() noexcept { put16(0xDE00); }

  /** @brief Data: @p n in the byte order of the instructions, little-endian. */
  void word(std::uint32_t n) noexcept {
    put16(n & 0xFFFFU);
    put16(n >> 16U);
  }
  /** @brief Fills up to a multiple of @p size, a power of two, with instructions that trap. */
  MICROJIT_API void align(std::size_t size) noexcept;
  [[nodiscard]] std::size_t size() const noexcept { return code_.size(); }

  /**
   * @brief Resolves the labels.
   *
   * An error if memory has run out before, or a label that is used was never bound (`invalid_argument`) or is too far
   * away (`out_of_range`).
   */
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
  static constexpr std::size_t most_code = std::size_t{1} << 24U; ///< So that every jump and call reaches.

  struct fixup {
    enum class kind : std::uint8_t { jump, conditional, call, word };
    kind what = kind::jump;
    std::uint32_t at = 0; ///< Of the instruction, which has 32 bits.
    label to{};
  };

  [[nodiscard]] static constexpr unsigned number(reg r) noexcept { return static_cast<unsigned>(r); }
  /** @brief Most instructions of 16 bits have only 3 for a register. */
  [[nodiscard]] static constexpr bool low(reg r) noexcept { return number(r) < 8U; }
  /** @brief An instruction of 16 bits that sets the flags, except in an `if_then`, does what @p f asks for. */
  [[nodiscard]] bool short_fits(flags f) const noexcept {
    return f == flags::any || (conditional_ > 0U ? f == flags::keep : f == flags::set);
  }

  MICROJIT_API void half(unsigned bits) noexcept;
  /** @brief An instruction of 16 bits. */
  void put16(unsigned bits) noexcept {
    half(bits);
    conditional_ -= conditional_ > 0U ? 1U : 0U;
  }
  /** @brief An instruction of 32 bits. */
  void put32(unsigned first, unsigned second) noexcept {
    half(first);
    put16(second);
  }
  void three(unsigned first, reg a, unsigned second, reg to, reg b) noexcept {
    put32(first | number(a), second | number(to) << 8U | number(b));
  }
  /** @brief @p first with an operand that has an `immediate`. */
  MICROJIT_API void modified(unsigned first, reg a, reg to, std::uint32_t n) noexcept;
  /** @brief @p first with 12 bits as they are. */
  void plain(unsigned first, reg a, reg to, std::uint32_t n) noexcept {
    put32(first | number(a) | (n >> 11U & 1U) << 10U, (n >> 8U & 7U) << 12U | number(to) << 8U | (n & 0xFFU));
  }
  MICROJIT_API void with_shift(unsigned first, reg a, reg to, shifted b) noexcept;
  [[nodiscard]] MICROJIT_API bool short_alu(alu_op op, flags f, reg to, reg a, reg b) noexcept;
  [[nodiscard]] MICROJIT_API bool short_alu(alu_op op, flags f, reg to, reg a, std::uint32_t n) noexcept;
  MICROJIT_API void at_offset(access how, bool loads, reg r, reg base, std::int32_t offset) noexcept;
  MICROJIT_API void at_index(access how, bool loads, reg r, reg base, reg index, std::uint8_t shift) noexcept;
  MICROJIT_API void pair(unsigned first, reg a, reg b, reg base, std::int32_t offset) noexcept;
  MICROJIT_API void branch(fixup::kind what, unsigned condition, label l, bool always_long = false) noexcept;
  [[nodiscard]] MICROJIT_API unsigned read(std::size_t at) const noexcept;
  MICROJIT_API void write(std::size_t at, unsigned bits) noexcept;
  [[nodiscard]] MICROJIT_API bool resolve(const fixup &f, std::uint32_t target) noexcept;

  reloco::vector<std::uint8_t> code_;
  reloco::vector<std::uint32_t> labels_; ///< Where each is.
  reloco::vector<fixup> fixups_;
  unsigned conditional_ = 0; ///< So many of the next instructions belong to an `if_then`.
  bool failed_ = false;      ///< No memory for the code, or too much of it.
};

#if MICROJIT_SHARED_PROVIDE_DEFINITIONS
#include "encoder.ipp"
#endif

} // namespace microjit::arch::thumb
