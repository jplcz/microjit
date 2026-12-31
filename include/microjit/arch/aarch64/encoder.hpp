// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file encoder.hpp
 * @brief Machine code for AArch64 (A64), from Armv8.0-A on: one member function per operation.
 *
 * It runs on any host. The code is position independent: it refers only to itself, through labels. Destinations come
 * first, as in Arm's manuals. No operation uses the floating-point registers.
 *
 * @code
 * encoder e(alloc);
 * const label done = e.new_label();
 * e.compare(width::w32, reg::x0, 10);
 * e.jump_if(cond::below, done);
 * e.move_immediate(reg::x0, 10);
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

namespace microjit::arch::aarch64 {

/** @brief The same registers have 64 bits, or 32 of them, as the operation says. Writing 32 clears those above. */
enum class reg : std::uint8_t {
  x0,
  x1,
  x2,
  x3,
  x4,
  x5,
  x6,
  x7,
  x8,
  x9,
  x10,
  x11,
  x12,
  x13,
  x14,
  x15,
  x16,
  x17,
  x18, ///< Some systems have a use of their own for it.
  x19,
  x20,
  x21,
  x22,
  x23,
  x24,
  x25,
  x26,
  x27,
  x28,
  fp,
  lr,
  zr,      ///< Reads as 0, and forgets what is written.
  sp = zr, ///< The same number: the operation says which one it is.
};

enum class width : std::uint8_t { w32, w64 };
/** @brief The last bit sets the flags. The values are Arm's. */
enum class sum_op : std::uint8_t { add, adds, sub, subs };
/** @brief Those with an even number can have a number as an operand. */
enum class logic_op : std::uint8_t { and_, bic, orr, orn, eor, eon, ands, bics };
enum class shift_op : std::uint8_t { lsl, lsr, asr, ror };
/** @brief What of a register counts as an operand: some of the lowest bits, extended. */
enum class part : std::uint8_t { u8, u16, u32, u64, s8, s16, s32, s64 };
enum class bit_op : std::uint8_t { rbit, rev16, rev, clz };
/** @brief `a` if the condition holds. If not: `b`, `b + 1`, `~b` or `-b`. */
enum class select_op : std::uint8_t { select, increment, invert, negate };
/** @brief What a load or store moves. The signed ones are only for loads, and extend to 64 bits. */
enum class access : std::uint8_t { u8, u16, w32, w64, s8, s16, s32 };

/** @brief What the atomic accesses of Armv8.1 do with the memory and a register. The values are Arm's. */
enum class atomic_op : std::uint8_t { add, clear, eor, set, smax, smin, umax, umin, swap };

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

/** @brief A register, shifted by less than its width. Sums cannot have `ror`. */
struct shifted {
  reg r = reg::x0;
  shift_op by = shift_op::lsl;
  std::uint8_t amount = 0;
};

/** @brief A position in the code, to jump to or load from. It belongs to one encoder. */
struct label {
  std::uint32_t index = ~std::uint32_t{0};
};

/** @brief The 13 bits that stand for @p n as an operand of `logic`; empty if there are none. */
[[nodiscard]] MICROJIT_API reloco::optional<std::uint32_t> logic_immediate(width w, std::uint64_t n) noexcept;
/** @brief `sum` can add @p n, or do the opposite with -@p n. */
[[nodiscard]] MICROJIT_API bool can_add(width w, std::uint64_t n) noexcept;
/** @brief Bytes that @p how moves. */
[[nodiscard]] constexpr unsigned size_of(access how) noexcept { return 1U << (static_cast<unsigned>(how) & 3U); }
/** @brief A load or store reaches @p offset from its base. */
[[nodiscard]] constexpr bool reaches(access how, std::int64_t offset) noexcept {
  const auto size = static_cast<std::int64_t>(size_of(how));
  return (offset >= -256 && offset < 256) || (offset >= 0 && offset < 4096 * size && offset % size == 0);
}
/** @brief `load_pair` and `store_pair` reach @p offset from their base. */
[[nodiscard]] constexpr bool pair_reaches(std::int64_t offset) noexcept {
  return offset >= -512 && offset <= 504 && offset % 8 == 0;
}

class RELOCO_OWNER encoder {
public:
  explicit encoder(reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : code_(alloc), labels_(alloc), fixups_(alloc) {}

  // --- Moves ---

  void move(width w, reg to, reg from) noexcept { logic(logic_op::orr, w, to, reg::zr, shifted{from}); }
  /** @brief Any number, in up to 4 instructions. */
  MICROJIT_API void move_immediate(reg to, std::uint64_t n) noexcept;
  /** @brief The 8 bytes at @p from, less than 1 MiB away. */
  void load_word(reg to, label from) noexcept { refer(0x58000000U | number(to), from); }

  /** @brief The address of this instruction plus @p bytes, a multiple of 4 below 1 MiB. */
  void address_after(reg to, std::uint32_t bytes) noexcept { put(0x10000000U | bytes / 4U << 5U | number(to)); }

  // --- Arithmetic ---

  void sum(sum_op op, width w, reg to, reg a, shifted b) noexcept {
    put(0x0B000000U | static_cast<unsigned>(op) << 29U | size(w) | static_cast<unsigned>(b.by) << 22U | rm(b.r) |
        unsigned{b.amount} << 10U | rn(a) | number(to));
  }
  void sum(sum_op op, width w, reg to, reg a, reg b) noexcept { sum(op, w, to, a, shifted{b}); }
  /** @brief A number that `can_add`. @p a is sp rather than zr, as is @p to if the flags are not set. */
  MICROJIT_API void sum(sum_op op, width w, reg to, reg a, std::uint64_t n) noexcept;
  /** @brief @p b extended and then shifted left by up to 4. sp as for a number. */
  void sum(sum_op op, width w, reg to, reg a, reg b, part of, unsigned left) noexcept {
    put(0x0B200000U | static_cast<unsigned>(op) << 29U | size(w) | rm(b) | static_cast<unsigned>(of) << 13U |
        left << 10U | rn(a) | number(to));
  }
  /** @brief With the carry; the opposite of a borrow is one. */
  void sum_with_carry(sum_op op, width w, reg to, reg a, reg b) noexcept {
    put(0x1A000000U | static_cast<unsigned>(op) << 29U | size(w) | rm(b) | rn(a) | number(to));
  }
  void compare(width w, reg a, reg b) noexcept { sum(sum_op::subs, w, reg::zr, a, b); }
  void compare(width w, reg a, shifted b) noexcept { sum(sum_op::subs, w, reg::zr, a, b); }
  void compare(width w, reg a, std::uint64_t n) noexcept { sum(sum_op::subs, w, reg::zr, a, n); }
  void logic(logic_op op, width w, reg to, reg a, shifted b) noexcept {
    const unsigned o = static_cast<unsigned>(op);
    put(0x0A000000U | (o >> 1U) << 29U | (o & 1U) << 21U | size(w) | static_cast<unsigned>(b.by) << 22U | rm(b.r) |
        unsigned{b.amount} << 10U | rn(a) | number(to));
  }
  void logic(logic_op op, width w, reg to, reg a, reg b) noexcept { logic(op, w, to, a, shifted{b}); }
  /** @brief With a number that has a `logic_immediate`. */
  MICROJIT_API void logic(logic_op op, width w, reg to, reg a, std::uint64_t n) noexcept;
  /** @brief By less than the width. */
  MICROJIT_API void shift(shift_op op, width w, reg to, reg from, unsigned amount) noexcept;
  /** @brief By the lowest 5 or 6 bits of @p amount. */
  void shift(shift_op op, width w, reg to, reg from, reg amount) noexcept {
    put(0x1AC02000U | size(w) | rm(amount) | static_cast<unsigned>(op) << 10U | rn(from) | number(to));
  }
  /** @brief @p count bits from bit @p first on, extended to the width. */
  void extract(bool is_signed, width w, reg to, reg from, unsigned first, unsigned count) noexcept {
    bit_field(is_signed, w, to, from, first, first + count - 1U);
  }
  /** @brief `c + a * b`, and `c - a * b` */
  void multiply_add(width w, reg to, reg a, reg b, reg c) noexcept { three(0x1B000000U | size(w), to, a, b, c); }
  void multiply_subtract(width w, reg to, reg a, reg b, reg c) noexcept { three(0x1B008000U | size(w), to, a, b, c); }
  void multiply(width w, reg to, reg a, reg b) noexcept { multiply_add(w, to, a, b, reg::zr); }
  /** @brief All 64 bits of the product of two registers of 32. */
  void multiply_long(bool is_signed, reg to, reg a, reg b) noexcept {
    three(is_signed ? 0x9B200000U : 0x9BA00000U, to, a, b, reg::zr);
  }
  /** @brief The upper 64 bits of the product of two registers of 64. */
  void multiply_high(bool is_signed, reg to, reg a, reg b) noexcept {
    three(is_signed ? 0x9B400000U : 0x9BC00000U, to, a, b, reg::zr);
  }
  /** @brief Rounds towards 0. By 0 gives 0. */
  void divide(bool is_signed, width w, reg to, reg a, reg b) noexcept {
    put((is_signed ? 0x1AC00C00U : 0x1AC00800U) | size(w) | rm(b) | rn(a) | number(to));
  }
  /** @brief `rev` turns all bytes of the width around, and `rev16` those of each half word. */
  void bits(bit_op op, width w, reg to, reg from) noexcept {
    const unsigned code = op == bit_op::clz                      ? 4U
                          : op == bit_op::rev && w == width::w64 ? 3U
                                                                 : static_cast<unsigned>(op);
    put(0x5AC00000U | size(w) | code << 10U | rn(from) | number(to));
  }
  void select(select_op op, width w, reg to, reg a, reg b, cond c) noexcept {
    const unsigned o = static_cast<unsigned>(op);
    put(0x1A800000U | size(w) | (o >> 1U) << 30U | (o & 1U) << 10U | rm(b) | static_cast<unsigned>(c) << 12U | rn(a) |
        number(to));
  }
  /** @brief 1 if @p c holds, or else 0. */
  void set_if(reg to, cond c) noexcept {
    select(select_op::increment, width::w32, to, reg::zr, reg::zr, aarch64::negate(c));
  }

  // --- Memory ---

  /** @brief At `base + offset`, which it must reach. */
  void load(access how, reg to, reg base, std::int64_t offset) noexcept { at_offset(how, true, to, base, offset); }
  void store(access how, reg from, reg base, std::int64_t offset) noexcept {
    at_offset(how, false, from, base, offset);
  }
  /** @brief At `base + index`, with the index extended if it is `u32` or `s32`, and then times the size if @p scaled.
   */
  void load(access how, reg to, reg base, reg index, part of, bool scaled) noexcept {
    at_index(how, true, to, base, index, of, scaled);
  }
  void store(access how, reg from, reg base, reg index, part of, bool scaled) noexcept {
    at_index(how, false, from, base, index, of, scaled);
  }
  /** @brief Two registers of 64 bits. */
  void load_pair(reg first, reg second, reg base, std::int32_t offset) noexcept {
    pair(0xA9400000U, first, second, base, offset);
  }
  void store_pair(reg first, reg second, reg base, std::int32_t offset) noexcept {
    pair(0xA9000000U, first, second, base, offset);
  }
  /** @brief Subtracts @p bytes from sp, and stores there. */
  void push_pair(reg first, reg second, std::int32_t bytes) noexcept {
    pair(0xA9800000U, first, second, reg::sp, -bytes);
  }
  /** @brief Loads from sp, and adds @p bytes to it. */
  void pop_pair(reg first, reg second, std::int32_t bytes) noexcept {
    pair(0xA8C00000U, first, second, reg::sp, bytes);
  }

  // --- Atomics. The address is a multiple of the size; the signed kinds of `access` are not for these ---

  /** @brief The accesses that come after it, in this order, are done after it. */
  void load_acquire(access how, reg to, reg base) noexcept { put(0x08DFFC00U | atomic(how, base) | number(to)); }
  void store_release(access how, reg from, reg base) noexcept { put(0x089FFC00U | atomic(how, base) | number(from)); }
  void load_exclusive(access how, bool acquires, reg to, reg base) noexcept {
    put(0x085F7C00U | (acquires ? 1U << 15U : 0U) | atomic(how, base) | number(to));
  }
  /** @brief @p failed becomes 0 if it was stored, and else 1. It is another register than the others. */
  void store_exclusive(access how, bool releases, reg failed, reg from, reg base) noexcept {
    put(0x08007C00U | (releases ? 1U << 15U : 0U) | rm(failed) | atomic(how, base) | number(from));
  }
  /** @brief Changes the memory by @p op and @p by. @p old becomes what was there. Armv8.1. */
  void atomic(atomic_op op, access how, bool acquires, bool releases, reg by, reg old, reg base) noexcept {
    put(0x38200000U | (acquires ? 1U << 23U : 0U) | (releases ? 1U << 22U : 0U) |
        static_cast<std::uint32_t>(op) << 12U | rm(by) | atomic(how, base) | number(old));
  }
  /** @brief Stores @p wanted if the memory is as @p old, which becomes what was there. Armv8.1. */
  void compare_exchange(access how, bool acquires, bool releases, reg old, reg wanted, reg base) noexcept {
    put(0x08A07C00U | (acquires ? 1U << 22U : 0U) | (releases ? 1U << 15U : 0U) | rm(old) | atomic(how, base) |
        number(wanted));
  }
  /** @brief `dmb ish`, or `dmb ishld`, which is only about loads before it. */
  void barrier(bool only_loads) noexcept { put(only_loads ? 0xD50339BFU : 0xD5033BBFU); }

  // --- Control ---

  [[nodiscard]] MICROJIT_API label new_label() noexcept;
  /** @brief Puts @p l here. Once for each label. */
  MICROJIT_API void bind(label l) noexcept;
  void jump(label l) noexcept { refer(0x14000000U, l); }
  /** @brief Within 1 MiB, as the next two. */
  void jump_if(cond c, label l) noexcept { refer(0x54000000U | static_cast<unsigned>(c), l); }
  void jump_if_zero(width w, reg r, label l) noexcept { refer(0x34000000U | size(w) | number(r), l); }
  void jump_if_not_zero(width w, reg r, label l) noexcept { refer(0x35000000U | size(w) | number(r), l); }
  void call(label l) noexcept { refer(0x94000000U, l); }
  void jump(reg to) noexcept { put(0xD61F0000U | rn(to)); }
  void call(reg to) noexcept { put(0xD63F0000U | rn(to)); }
  void ret() noexcept { put(0xD65F03C0U); }
  /** @brief An instruction that faults. */
  void trap() noexcept { put(0xD4200000U); }

  /** @brief Data: 8 bytes, little-endian. */
  void word(std::uint64_t n) noexcept {
    put(static_cast<std::uint32_t>(n & 0xFFFFFFFFU));
    put(static_cast<std::uint32_t>(n >> 32U));
  }
  /** @brief Fills up to a multiple of @p bytes, a power of two, with instructions that trap. */
  MICROJIT_API void align(std::size_t bytes) noexcept;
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
  static constexpr std::size_t most_code = std::size_t{1} << 27U; ///< So that every jump and call reaches.

  struct fixup {
    std::uint32_t at = 0; ///< Of the instruction.
    label to{};
  };

  [[nodiscard]] static constexpr std::uint32_t number(reg r) noexcept { return static_cast<std::uint32_t>(r); }
  [[nodiscard]] static constexpr std::uint32_t rn(reg r) noexcept { return number(r) << 5U; }
  [[nodiscard]] static constexpr std::uint32_t rm(reg r) noexcept { return number(r) << 16U; }
  [[nodiscard]] static constexpr std::uint32_t size(width w) noexcept { return w == width::w64 ? 1U << 31U : 0U; }

  [[nodiscard]] static constexpr std::uint32_t atomic(access how, reg base) noexcept {
    return (static_cast<std::uint32_t>(how) & 3U) << 30U | rn(base);
  }

  MICROJIT_API void put(std::uint32_t instruction) noexcept;
  void three(std::uint32_t instruction, reg to, reg a, reg b, reg c) noexcept {
    put(instruction | rm(b) | number(c) << 10U | rn(a) | number(to));
  }
  void bit_field(bool is_signed, width w, reg to, reg from, unsigned r, unsigned s) noexcept {
    put((is_signed ? 0x13000000U : 0x53000000U) | size(w) | (w == width::w64 ? 1U << 22U : 0U) | r << 16U | s << 10U |
        rn(from) | number(to));
  }
  MICROJIT_API void at_offset(access how, bool loads, reg r, reg base, std::int64_t offset) noexcept;
  MICROJIT_API void at_index(access how, bool loads, reg r, reg base, reg index, part of, bool scaled) noexcept;
  void pair(std::uint32_t instruction, reg a, reg b, reg base, std::int32_t offset) noexcept {
    put(instruction | (static_cast<std::uint32_t>(offset / 8) & 0x7FU) << 15U | number(b) << 10U | rn(base) |
        number(a));
  }
  /** @brief An instruction with the distance to @p l in it. */
  MICROJIT_API void refer(std::uint32_t instruction, label l) noexcept;
  [[nodiscard]] MICROJIT_API bool resolve(const fixup &f, std::uint32_t target) noexcept;

  reloco::vector<std::uint8_t> code_;
  reloco::vector<std::uint32_t> labels_; ///< Where each is.
  reloco::vector<fixup> fixups_;
  bool failed_ = false; ///< No memory for the code, or too much of it.
};

#if MICROJIT_SHARED_PROVIDE_DEFINITIONS
#include "encoder.ipp"
#endif

} // namespace microjit::arch::aarch64
