// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file encoder.hpp
 * @brief Machine code for RISC-V with 32 or 64 bits: one member function per form of instruction.
 *
 * It runs on any host. The code is position independent: it refers only to itself, through labels. Destinations come
 * first, as in assembly. Every instruction has 4 bytes; there are no compressed ones. The encoder does not know what a
 * CPU has: the operations say which extension they need beyond I and M.
 *
 * A branch reaches 4 KiB, and a `jump` or `call` 1 MiB. With `distance::far`, branches forward and calls are made of
 * two instructions and reach further. Try `near` first, and if `try_finish` gives `out_of_range`, make all of it again.
 *
 * @code
 * encoder e(alloc, width::w64);
 * const label done = e.new_label();
 * e.load_immediate(reg::t0, 10);
 * e.branch(cond::below, reg::a0, reg::t0, done);
 * e.move(reg::a0, reg::t0);
 * e.bind(done);
 * ...
 * RELOCO_RETURN_IF_ERROR(e.try_finish());   // the first thing that went wrong, if anything did
 * place(e.code());
 * @endcode
 */

#include <microjit/detail/compat.hpp>

#include <reloco/allocator.hpp>
#include <reloco/array.hpp>
#include <reloco/bit_ops.hpp>
#include <reloco/error.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/span.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>
#include <utility>

namespace microjit::arch::riscv {

enum class reg : std::uint8_t {
  zero, ///< Reads as 0, and forgets what is written.
  ra,
  sp,
  gp, ///< Belongs to the system, as `tp`.
  tp,
  t0,
  t1,
  t2,
  fp, ///< Or s0.
  s1,
  a0,
  a1,
  a2,
  a3,
  a4,
  a5,
  a6,
  a7,
  s2,
  s3,
  s4,
  s5,
  s6,
  s7,
  s8,
  s9,
  s10,
  s11,
  t3,
  t4,
  t5,
  t6,
};

/** @brief The size of registers. */
enum class width : std::uint8_t { w32, w64 };
enum class distance : std::uint8_t { near, far };

/** @brief With two registers. The values are the bits of the instruction. Those with a `w` are for 64 bits only. */
enum class op : std::uint32_t {
  add = 0x00000033,
  sub = 0x40000033,
  sll = 0x00001033,
  slt = 0x00002033,
  sltu = 0x00003033,
  xor_ = 0x00004033,
  srl = 0x00005033,
  sra = 0x40005033,
  or_ = 0x00006033,
  and_ = 0x00007033,
  addw = 0x0000003B,
  subw = 0x4000003B,
  sllw = 0x0000103B,
  srlw = 0x0000503B,
  sraw = 0x4000503B,
  mul = 0x02000033,
  mulh = 0x02001033,
  mulhu = 0x02003033,
  div = 0x02004033,
  divu = 0x02005033,
  rem = 0x02006033,
  remu = 0x02007033,
  mulw = 0x0200003B,
  divw = 0x0200403B,
  divuw = 0x0200503B,
  remw = 0x0200603B,
  remuw = 0x0200703B,
  sh1add = 0x20002033, ///< `(a << 1) + b`. This and the next three: Zba.
  sh2add = 0x20004033,
  sh3add = 0x20006033,
  add_uw = 0x0800003B, ///< The lowest 32 bits of `a`, and `b`.
  andn = 0x40007033,   ///< From here on: Zbb.
  orn = 0x40006033,
  xnor = 0x40004033,
  min = 0x0A004033,
  minu = 0x0A005033,
  max = 0x0A006033,
  maxu = 0x0A007033,
  rol = 0x60001033,
  ror = 0x60005033,
  rolw = 0x6000103B,
  rorw = 0x6000503B,
  czero_eqz = 0x0E005033, ///< `b == 0 ? 0 : a`. This and the next one: Zicond.
  czero_nez = 0x0E007033,
};

/** @brief With a register and a number from -2048 to 2047. */
enum class op_imm : std::uint32_t {
  add = 0x00000013,
  slt = 0x00002013,
  sltu = 0x00003013,
  xor_ = 0x00004013,
  or_ = 0x00006013,
  and_ = 0x00007013,
  addw = 0x0000001B,
};

/** @brief With a register and an amount less than its bits. */
enum class shift_op : std::uint32_t {
  sll = 0x00001013,
  srl = 0x00005013,
  sra = 0x40005013,
  sllw = 0x0000101B,
  srlw = 0x0000501B,
  sraw = 0x4000501B,
  ror = 0x60005013, ///< Zbb, as the next one.
  rorw = 0x6000501B,
};

/** @brief What an atomic access does with the memory and a register. */
enum class atomic_op : std::uint32_t {
  add = 0x0000002F,
  swap = 0x0800002F,
  xor_ = 0x2000002F,
  or_ = 0x4000002F,
  and_ = 0x6000002F,
  min = 0x8000002F,
  max = 0xA000002F,
  minu = 0xC000002F,
  maxu = 0xE000002F,
};

/** @brief With one register. All of Zbb. */
enum class unary_op : std::uint32_t {
  clz = 0x60001013,
  ctz = 0x60101013,
  cpop = 0x60201013,
  clzw = 0x6000101B,
  ctzw = 0x6010101B,
  cpopw = 0x6020101B,
  sext_b = 0x60401013,
  sext_h = 0x60501013,
  zext_h_32 = 0x08004033, ///< For registers of 32 bits, and the next one for those of 64.
  zext_h_64 = 0x0800403B,
  rev8_32 = 0x69805013, ///< The same.
  rev8_64 = 0x6B805013,
};

/** @brief Conditions for `branch`; the values are those in the instruction. The lowest bit negates. */
enum class cond : std::uint8_t {
  equal = 0,
  not_equal = 1,
  less = 4, ///< Signed.
  greater_equal = 5,
  below = 6, ///< Unsigned.
  above_equal = 7,
};

[[nodiscard]] constexpr cond negate(cond c) noexcept { return static_cast<cond>(static_cast<unsigned>(c) ^ 1U); }

/** @brief What a load or store moves. `s` extends with the sign, and `u` with zeros; for stores there is no difference.
 */
enum class access : std::uint8_t { s8, s16, s32, w64, u8, u16, u32 };

/** @brief A position in the code, to jump to or load from. It belongs to one encoder. */
struct label {
  std::uint32_t index = ~std::uint32_t{0};
};

/** @brief @p n is in the reach of instructions with a number: loads, stores and `op_imm`. */
[[nodiscard]] constexpr bool is_small(std::int64_t n) noexcept { return n >= -2048 && n < 2048; }

class RELOCO_OWNER encoder {
public:
  explicit encoder(reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND, width registers,
                   distance d = distance::near) noexcept
      : code_(alloc), labels_(alloc), fixups_(alloc), registers_(registers), distance_(d) {}

  // --- Registers and numbers ---

  void alu(op o, reg to, reg a, reg b) noexcept { put(static_cast<std::uint32_t>(o) | rs2(b) | rs1(a) | rd(to)); }
  void alu(op_imm o, reg to, reg a, std::int64_t n) noexcept {
    RELOCO_ASSERT(is_small(n), "riscv: a number of more than 12 bits");
    put(static_cast<std::uint32_t>(o) | low_bits(n, 12) << 20U | rs1(a) | rd(to));
  }
  void shift(shift_op o, reg to, reg from, unsigned amount) noexcept {
    put(static_cast<std::uint32_t>(o) | amount << 20U | rs1(from) | rd(to));
  }
  void unary(unary_op o, reg to, reg from) noexcept { put(static_cast<std::uint32_t>(o) | rs1(from) | rd(to)); }
  void move(reg to, reg from) noexcept { alu(op_imm::add, to, from, 0); }
  /** @brief Any number, in up to 8 instructions. Of a number for 32-bit registers only the lowest 32 bits count. */
  MICROJIT_API void load_immediate(reg to, std::uint64_t n) noexcept;

  // --- Memory ---

  void load(access how, reg to, reg base, std::int64_t offset) noexcept {
    RELOCO_ASSERT(is_small(offset), "riscv: an offset that is too great");
    put(0x03U | static_cast<std::uint32_t>(how) << 12U | low_bits(offset, 12) << 20U | rs1(base) | rd(to));
  }
  void store(access how, reg from, reg base, std::int64_t offset) noexcept {
    RELOCO_ASSERT(is_small(offset), "riscv: an offset that is too great");
    put(0x23U | (static_cast<std::uint32_t>(how) & 3U) << 12U | low_bits(offset, 5) << 7U |
        low_bits(offset / 32 - (offset % 32 < 0 ? 1 : 0), 7) << 25U | rs2(from) | rs1(base));
  }
  // --- Atomics, of the extension A: `s32` or `w64`, at a multiple of the size ---

  /** @brief @p old becomes what was there, with its sign. */
  void atomic(atomic_op o, access how, bool acquires, bool releases, reg old, reg by, reg at) noexcept {
    put(static_cast<std::uint32_t>(o) | ordered(how, acquires, releases) | rs2(by) | rs1(at) | rd(old));
  }
  void load_reserved(access how, bool acquires, bool releases, reg to, reg at) noexcept {
    put(0x1000002FU | ordered(how, acquires, releases) | rs1(at) | rd(to));
  }
  /** @brief @p failed becomes 0 if it was stored. */
  void store_conditional(access how, bool releases, reg failed, reg from, reg at) noexcept {
    put(0x1800002FU | ordered(how, false, releases) | rs2(from) | rs1(at) | rd(failed));
  }
  /** @brief Accesses before it are done before those after it: loads and stores (2 and 1) of each. */
  void fence(unsigned before, unsigned after) noexcept { put(0x0000000FU | before << 24U | after << 20U); }
  /** @brief The same for all, but a load after it may be done before a store before it. */
  void fence_tso() noexcept { put(0x8330000FU); }

  /** @brief The word of the size of a register at @p from. */
  void load_word(reg to, label from) noexcept {
    refer(fixup::kind::far, from);
    put(0x17U | rd(to)); // auipc
    put((registers_ == width::w64 ? 0x3003U : 0x2003U) | rs1(to) | rd(to));
  }

  /** @brief The address of this instruction. */
  void address_here(reg to) noexcept { put(0x17U | rd(to)); }

  // --- Control ---

  [[nodiscard]] MICROJIT_API label new_label() noexcept;
  /** @brief Puts @p l here. Once for each label. */
  MICROJIT_API void bind(label l) noexcept;
  /** @brief Goes to @p l if @p c holds between @p a and @p b. */
  MICROJIT_API void branch(cond c, reg a, reg b, label l) noexcept;
  /** @brief The same to a label that comes within 4 KiB, whatever the encoder's `distance` is. */
  void branch_over(cond c, reg a, reg b, label l) noexcept {
    refer(fixup::kind::branch, l);
    put(0x63U | static_cast<std::uint32_t>(c) << 12U | rs2(b) | rs1(a));
  }
  /** @brief Within 1 MiB. */
  void jump(label l) noexcept {
    refer(fixup::kind::jump, l);
    put(0x6FU);
  }
  void call(label l) noexcept { go(reg::ra, reg::ra, l); }
  /** @brief A jump to another function, which may be as far away as one that is called. Far ones change @p other. */
  void jump_to_function(label l, reg other) noexcept { go(reg::zero, other, l); }
  void jump(reg to) noexcept { put(0x67U | rs1(to)); }
  /** @brief To @p to plus @p offset, a small number. */
  void jump(reg to, std::int64_t offset) noexcept { put(0x67U | low_bits(offset, 12) << 20U | rs1(to)); }
  void call(reg to) noexcept { put(0x67U | rs1(to) | rd(reg::ra)); }
  void ret() noexcept { jump(reg::ra); }
  /** @brief An instruction that is illegal on every CPU. */
  void trap() noexcept { put(0xC0001073U); }

  /** @brief Data: 4 bytes, little-endian. */
  void word(std::uint32_t n) noexcept { put(n); }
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
  static constexpr std::size_t most_code = std::size_t{1} << 30U; ///< So that every pair of instructions reaches.

  struct fixup {
    enum class kind : std::uint8_t {
      branch,
      jump,
      far, ///< `auipc`, and an instruction with the lowest 12 bits.
    };
    kind what = kind::jump;
    std::uint32_t at = 0;
    label to{};
  };

  [[nodiscard]] static constexpr std::uint32_t number(reg r) noexcept { return static_cast<std::uint32_t>(r); }
  [[nodiscard]] static constexpr std::uint32_t rd(reg r) noexcept { return number(r) << 7U; }
  [[nodiscard]] static constexpr std::uint32_t rs1(reg r) noexcept { return number(r) << 15U; }
  [[nodiscard]] static constexpr std::uint32_t rs2(reg r) noexcept { return number(r) << 20U; }
  /** @brief The lowest @p count bits in two's complement. */
  [[nodiscard]] static constexpr std::uint32_t low_bits(std::int64_t n, unsigned count) noexcept {
    return static_cast<std::uint32_t>(static_cast<std::uint64_t>(n) & reloco::low_bits<std::uint64_t>(count));
  }

  [[nodiscard]] static constexpr std::uint32_t ordered(access how, bool acquires, bool releases) noexcept {
    return static_cast<std::uint32_t>(how) << 12U | (acquires ? 1U << 26U : 0U) | (releases ? 1U << 25U : 0U);
  }

  MICROJIT_API void put(std::uint32_t instruction) noexcept;
  MICROJIT_API void refer(fixup::kind what, label l) noexcept;
  MICROJIT_API void go(reg link, reg other, label l) noexcept;
  /** @brief A number that fits 32 bits with its sign. */
  MICROJIT_API void load_short(reg to, std::int64_t n) noexcept;
  void patch(std::size_t at, std::uint32_t bits) noexcept {
    for (std::size_t i = 0; i < 4U; ++i) {
      code_[at + i] = static_cast<std::uint8_t>(code_[at + i] | (bits >> 8U * i & 0xFFU));
    }
  }
  [[nodiscard]] MICROJIT_API bool resolve(const fixup &f, std::uint32_t target) noexcept;

  reloco::vector<std::uint8_t> code_;
  reloco::vector<std::uint32_t> labels_; ///< Where each is.
  reloco::vector<fixup> fixups_;
  width registers_;
  distance distance_;
  bool failed_ = false; ///< No memory for the code, or too much of it.
};

#if MICROJIT_SHARED_PROVIDE_DEFINITIONS
#include "encoder.ipp"
#endif

} // namespace microjit::arch::riscv
