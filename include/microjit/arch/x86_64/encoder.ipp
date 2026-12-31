// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file encoder.ipp
 * @brief Out-of-line bodies for `encoder.hpp`, which includes this inside `namespace microjit::arch::x86_64`.
 */

namespace detail {

[[nodiscard]] constexpr bool fits8(std::int64_t n) noexcept { return n >= -128 && n <= 127; }

} // namespace detail

MICROJIT_API void encoder::put(unsigned byte) noexcept {
  if (!failed_) {
    failed_ = code_.size() >= most_code || !code_.try_push_back(static_cast<std::uint8_t>(byte));
  }
}

MICROJIT_API void encoder::put32(std::uint32_t n) noexcept {
  for (unsigned shift = 0; shift < 32U; shift += 8U) {
    put((n >> shift) & 0xFFU);
  }
}

/** @brief An immediate of size @p w, at most 32 bits. */
MICROJIT_API void encoder::put_sized(width w, std::int32_t n) noexcept {
  const auto bits = static_cast<std::uint32_t>(n);
  if (w == width::w8) {
    put(bits & 0xFFU);
  } else if (w == width::w16) {
    put(bits & 0xFFU);
    put((bits >> 8U) & 0xFFU);
  } else {
    put32(bits);
  }
}

MICROJIT_API void encoder::prefixes(width w, const extension &e) noexcept {
  if (w == width::w16) {
    put(0x66);
  }
  const unsigned rex =
      (w == width::w64 ? 8U : 0U) | (number(e.r) >> 3U) << 2U | (number(e.x) >> 3U) << 1U | number(e.b) >> 3U;
  if (rex != 0U || e.low_byte) {
    put(0x40U | rex);
  }
}

/** @brief ModRM, SIB and displacement. */
MICROJIT_API void encoder::address(unsigned field, memory m) noexcept {
  RELOCO_ASSERT(m.shift <= 3U, "x86-64: an index is scaled by 1, 2, 4 or 8");
  const unsigned base = number(m.base) & 7U;
  const bool needs_offset = base == 5U; // rbp and r13 without one mean something else
  const unsigned mode = m.offset == 0 && !needs_offset ? 0U : detail::fits8(m.offset) ? 1U : 2U;
  const bool has_sib = m.index != reg::rsp || base == 4U;
  put(mode << 6U | (field & 7U) << 3U | (has_sib ? 4U : base));
  if (has_sib) {
    put(unsigned{m.shift} << 6U | (number(m.index) & 7U) << 3U | base);
  }
  if (mode == 1U) {
    put_sized(width::w8, m.offset);
  } else if (mode == 2U) {
    put_sized(width::w32, m.offset);
  }
}

MICROJIT_API void encoder::rr(width w, unsigned op, reg rm, reg field) noexcept {
  extension e;
  e.r = field;
  e.b = rm;
  // Without the prefix, 4 to 7 are ah to bh.
  e.low_byte = w == width::w8 && ((number(rm) & 0xCU) == 4U || (number(field) & 0xCU) == 4U);
  prefixes(w, e);
  opcode(op);
  put(0xC0U | (number(field) & 7U) << 3U | (number(rm) & 7U));
}

MICROJIT_API void encoder::rm(width w, unsigned op, reg field, memory m) noexcept {
  extension e;
  e.r = field;
  e.x = m.index;
  e.b = m.base;
  e.low_byte = w == width::w8 && (number(field) & 0xCU) == 4U;
  prefixes(w, e);
  opcode(op);
  address(number(field), m);
}

MICROJIT_API void encoder::digit(width w, unsigned op, unsigned field, reg rm) noexcept {
  extension e;
  e.b = rm;
  e.low_byte = w == width::w8 && (number(rm) & 0xCU) == 4U;
  prefixes(w, e);
  opcode(op);
  put(0xC0U | field << 3U | (number(rm) & 7U));
}

MICROJIT_API void encoder::digit(width w, unsigned op, unsigned field, memory m) noexcept {
  extension e;
  e.x = m.index;
  e.b = m.base;
  prefixes(w, e);
  opcode(op);
  address(field, m);
}

MICROJIT_API void encoder::short_form(unsigned op, width w, reg r) noexcept {
  extension e;
  e.b = r;
  prefixes(w, e);
  opcode(op | (number(r) & 7U));
}

MICROJIT_API void encoder::move_immediate(reg to, std::uint64_t n) noexcept {
  const auto low = static_cast<std::int32_t>(static_cast<std::uint32_t>(n));
  if (n <= 0xFFFFFFFFU) {
    short_form(0xB8, width::w32, to);
    put32(static_cast<std::uint32_t>(n));
  } else if (static_cast<std::uint64_t>(std::int64_t{low}) == n) {
    digit(width::w64, 0xC7, 0, to);
    put_sized(width::w32, low);
  } else {
    move_address(to, n);
  }
}

MICROJIT_API void encoder::move_address(reg to, std::uint64_t n) noexcept {
  short_form(0xB8, width::w64, to);
  put32(static_cast<std::uint32_t>(n));
  put32(static_cast<std::uint32_t>(n >> 32U));
}

MICROJIT_API void encoder::load_address_after(reg to, std::int32_t offset) noexcept {
  const unsigned r = static_cast<unsigned>(to);
  put(0x48U | (r >> 3U) << 2U);
  put(0x8D);
  put((r & 7U) << 3U | 5U);
  put32(static_cast<std::uint32_t>(offset));
}

MICROJIT_API void encoder::align(std::size_t size) noexcept {
  while (!failed_ && code_.size() % size != 0U) {
    put(0xCC);
  }
}

MICROJIT_API void encoder::load(width w, reg to, memory from) noexcept {
  switch (w) {
  case width::w8:
    rm(width::w32, 0x0FB6, to, from);
    return;
  case width::w16:
    rm(width::w32, 0x0FB7, to, from);
    return;
  default:
    rm(w, 0x8B, to, from);
    return;
  }
}

MICROJIT_API void encoder::store_immediate(width w, memory to, std::int32_t n) noexcept {
  digit(w, sized(w, 0xC6), 0, to);
  put_sized(w, n);
}

MICROJIT_API void encoder::zero_extend(width from, reg to, reg source) noexcept {
  if (from == width::w32 || from == width::w64) {
    move(from, to, source);
    return;
  }
  extension e;
  e.r = to;
  e.b = source;
  e.low_byte = from == width::w8 && (number(source) & 0xCU) == 4U;
  prefixes(width::w32, e);
  opcode(from == width::w8 ? 0x0FB6U : 0x0FB7U);
  put(0xC0U | (number(to) & 7U) << 3U | (number(source) & 7U));
}

MICROJIT_API void encoder::sign_extend(width from, width to_width, reg to, reg source) noexcept {
  RELOCO_ASSERT(from < to_width && to_width >= width::w32, "x86-64: extension to 32 or 64 bits from fewer");
  extension e;
  e.r = to;
  e.b = source;
  e.low_byte = from == width::w8 && (number(source) & 0xCU) == 4U;
  prefixes(to_width, e);
  opcode(from == width::w8 ? 0x0FBEU : from == width::w16 ? 0x0FBFU : 0x63U);
  put(0xC0U | (number(to) & 7U) << 3U | (number(source) & 7U));
}

MICROJIT_API void encoder::alu(alu_op op, width w, reg to, std::int32_t n) noexcept {
  const bool small = w != width::w8 && detail::fits8(n);
  digit(w, small ? 0x83U : sized(w, 0x80), static_cast<unsigned>(op), to);
  put_sized(small ? width::w8 : w, n);
}

MICROJIT_API void encoder::alu(alu_op op, width w, memory to, std::int32_t n) noexcept {
  const bool small = w != width::w8 && detail::fits8(n);
  digit(w, small ? 0x83U : sized(w, 0x80), static_cast<unsigned>(op), to);
  put_sized(small ? width::w8 : w, n);
}

MICROJIT_API void encoder::test(width w, reg a, std::int32_t n) noexcept {
  digit(w, sized(w, 0xF6), 0, a);
  put_sized(w, n);
}

MICROJIT_API void encoder::multiply(width w, reg to, reg from, std::int32_t n) noexcept {
  RELOCO_ASSERT(w != width::w8, "x86-64: no such multiplication of 8 bits");
  const bool small = detail::fits8(n);
  rr(w, small ? 0x6BU : 0x69U, from, to);
  put_sized(small ? width::w8 : w, n);
}

MICROJIT_API void encoder::sign_fill(width w) noexcept {
  prefixes(w, extension{});
  opcode(0x99);
}

MICROJIT_API void encoder::shift(shift_op op, width w, reg r, std::uint8_t amount) noexcept {
  digit(w, sized(w, 0xC0), static_cast<unsigned>(op), r);
  put(amount);
}

MICROJIT_API void encoder::bits(bit_op op, width w, reg to, reg from) noexcept {
  RELOCO_ASSERT(w != width::w8, "x86-64: bits are not counted in 8 bits");
  if (op != bit_op::bsf && op != bit_op::bsr) {
    put(0xF3); // before a REX prefix, which is always the last
  }
  const unsigned code = op == bit_op::popcnt ? 0x0FB8U : op == bit_op::tzcnt || op == bit_op::bsf ? 0x0FBCU : 0x0FBDU;
  rr(w, code, from, to);
}

MICROJIT_API label encoder::new_label() noexcept {
  const label l{static_cast<std::uint32_t>(labels_.size())};
  if (!labels_.try_push_back(unbound)) {
    failed_ = true;
  }
  return l;
}

MICROJIT_API void encoder::bind(label l) noexcept {
  if (failed_) {
    return;
  }
  RELOCO_ASSERT(labels_[l.index] == unbound, "x86-64: a label is bound once");
  labels_[l.index] = static_cast<std::uint32_t>(code_.size());
}

MICROJIT_API void encoder::branch(unsigned near, unsigned far, label l) noexcept {
  if (failed_) {
    return;
  }
  const std::uint32_t target = labels_[l.index];
  if (near != 0U && target != unbound) {
    const std::int64_t distance = std::int64_t{target} - static_cast<std::int64_t>(code_.size()) - 2;
    if (detail::fits8(distance)) {
      put(near);
      put_sized(width::w8, static_cast<std::int32_t>(distance));
      return;
    }
  }
  opcode(far);
  if (!fixups_.try_push_back(fixup{static_cast<std::uint32_t>(code_.size()), l})) {
    failed_ = true;
  }
  put32(0);
}

MICROJIT_API reloco::result<void> encoder::try_finish() noexcept {
  if (failed_) {
    return reloco::unexpected(reloco::error::allocation_failed);
  }
  for (const fixup &f : fixups_) {
    const std::uint32_t target = labels_[f.to.index];
    if (target == unbound) {
      return reloco::unexpected(reloco::error::invalid_argument);
    }
    const std::uint32_t distance = target - f.at - 4U;
    for (std::size_t i = 0; i < 4U; ++i) {
      code_[std::size_t{f.at} + i] = static_cast<std::uint8_t>(distance >> (8U * i));
    }
  }
  fixups_.clear();
  return {};
}
