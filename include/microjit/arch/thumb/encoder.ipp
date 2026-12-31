// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file encoder.ipp
 * @brief Out-of-line bodies for `encoder.hpp`, which includes this inside `namespace microjit::arch::thumb`.
 */

MICROJIT_API reloco::optional<std::uint32_t> immediate(std::uint32_t n) noexcept {
  const std::uint32_t lowest = n & 0xFFU;
  const std::uint32_t second = n >> 8U & 0xFFU;
  if (n == lowest) {
    return n;
  }
  if (n == lowest * 0x00010001U) {
    return 0x100U | lowest;
  }
  if (n == second * 0x01000100U) {
    return 0x200U | second;
  }
  if (n == lowest * 0x01010101U) {
    return 0x300U | lowest;
  }
  // Eight bits, of which the highest is 1, anywhere else: rotated to the right by 8 to 31.
  const auto above = static_cast<std::uint32_t>(reloco::leading_zeros(n));
  const std::uint32_t top = n << above;
  if ((top & 0x00FFFFFFU) != 0U) {
    return reloco::nullopt;
  }
  return (above + 8U) << 7U | (top >> 24U & 0x7FU);
}

MICROJIT_API void encoder::half(unsigned bits) noexcept {
  if (!failed_) {
    failed_ = code_.size() >= most_code || !code_.try_push_back(static_cast<std::uint8_t>(bits & 0xFFU)) ||
              !code_.try_push_back(static_cast<std::uint8_t>(bits >> 8U & 0xFFU));
  }
}

MICROJIT_API void encoder::modified(unsigned first, reg a, reg to, std::uint32_t n) noexcept {
  const reloco::optional<std::uint32_t> bits = immediate(n);
  RELOCO_ASSERT(bits.has_value(), "thumb: a number that is no immediate");
  plain(first, a, to, bits.value());
}

MICROJIT_API void encoder::with_shift(unsigned first, reg a, reg to, shifted b) noexcept {
  RELOCO_ASSERT(b.amount < 32U && (b.amount != 0U || b.by == shift_op::lsl), "thumb: no such shift");
  const unsigned amount = b.amount;
  put32(first | number(a), (amount >> 2U) << 12U | number(to) << 8U | (amount & 3U) << 6U |
                               static_cast<unsigned>(b.by) << 4U | number(b.r));
}

// --- Moves ---

MICROJIT_API void encoder::move(reg to, reg from) noexcept {
  put16(0x4600U | (number(to) & 8U) << 4U | number(from) << 3U | (number(to) & 7U));
}

MICROJIT_API void encoder::move_immediate(reg to, std::uint32_t n, flags f) noexcept {
  RELOCO_ASSERT(f != flags::set, "thumb: the flags of a constant");
  if (n < 256U && low(to) && short_fits(f)) {
    put16(0x2000U | number(to) << 8U | n);
  } else if (immediate(n)) {
    modified(0xF040, reg::pc, to, n);
  } else if (immediate(~n)) {
    modified(0xF060, reg::pc, to, ~n);
  } else {
    // The lower half, which clears the upper one, and then that.
    plain(0xF240U | (n >> 12U & 15U), reg::r0, to, n & 0xFFFU);
    if (n > 0xFFFFU) {
      plain(0xF2C0U | n >> 28U, reg::r0, to, n >> 16U & 0xFFFU);
    }
  }
}

MICROJIT_API void encoder::invert(flags f, reg to, shifted from) noexcept {
  if (from.amount == 0U && low(to) && low(from.r) && short_fits(f)) {
    put16(0x43C0U | number(from.r) << 3U | number(to));
  } else {
    with_shift(f == flags::set ? 0xEA70U : 0xEA60U, reg::pc, to, from);
  }
}

// --- Arithmetic ---

/** @brief With 16 bits, if there is such an instruction. */
MICROJIT_API bool encoder::short_alu(alu_op op, flags f, reg to, reg a, reg b) noexcept {
  const bool commutes = op != alu_op::sub && op != alu_op::sbc && op != alu_op::bic && op != alu_op::rsb;
  if (commutes && to == b) {
    std::swap(a, b);
  }
  if (op == alu_op::add && f != flags::set && to == a && !(low(to) && low(b) && short_fits(f))) {
    put16(0x4400U | (number(to) & 8U) << 4U | number(b) << 3U | (number(to) & 7U)); // never sets flags
    return true;
  }
  if (!short_fits(f) || !low(to) || !low(a) || !low(b)) {
    return false;
  }
  const unsigned pair = number(b) << 3U | number(to);
  switch (op) {
  case alu_op::add:
    put16(0x1800U | number(b) << 6U | number(a) << 3U | number(to));
    return true;
  case alu_op::sub:
    put16(0x1A00U | number(b) << 6U | number(a) << 3U | number(to));
    return true;
  case alu_op::rsb:
    put16(0x1A00U | number(a) << 6U | number(b) << 3U | number(to));
    return true;
  default:
    break;
  }
  if (to != a) {
    return false;
  }
  switch (op) {
  case alu_op::and_:
    put16(0x4000U | pair);
    return true;
  case alu_op::eor:
    put16(0x4040U | pair);
    return true;
  case alu_op::adc:
    put16(0x4140U | pair);
    return true;
  case alu_op::sbc:
    put16(0x4180U | pair);
    return true;
  case alu_op::orr:
    put16(0x4300U | pair);
    return true;
  case alu_op::bic:
    put16(0x4380U | pair);
    return true;
  default:
    return false;
  }
}

MICROJIT_API void encoder::alu(alu_op op, flags f, reg to, reg a, shifted b) noexcept {
  if (b.amount == 0U && short_alu(op, f, to, a, b.r)) {
    return;
  }
  with_shift(0xEA00U | static_cast<unsigned>(op) << 5U | (f == flags::set ? 0x10U : 0U), a, to, b);
}

MICROJIT_API bool encoder::short_alu(alu_op op, flags f, reg to, reg a, std::uint32_t n) noexcept {
  const bool adds = op == alu_op::add;
  if (!adds && op != alu_op::sub) {
    if (op == alu_op::rsb && n == 0U && low(to) && low(a) && short_fits(f)) {
      put16(0x4240U | number(a) << 3U | number(to));
      return true;
    }
    return false;
  }
  if (a == reg::sp && f != flags::set && n % 4U == 0U) {
    if (to == reg::sp && n < 512U) {
      put16((adds ? 0xB000U : 0xB080U) | n / 4U);
      return true;
    }
    if (adds && low(to) && n < 1024U) {
      put16(0xA800U | number(to) << 8U | n / 4U);
      return true;
    }
  }
  if (!low(to) || !low(a) || !short_fits(f)) {
    return false;
  }
  if (n < 8U) {
    put16((adds ? 0x1C00U : 0x1E00U) | n << 6U | number(a) << 3U | number(to));
    return true;
  }
  if (to == a && n < 256U) {
    put16((adds ? 0x3000U : 0x3800U) | number(to) << 8U | n);
    return true;
  }
  return false;
}

MICROJIT_API void encoder::alu(alu_op op, flags f, reg to, reg a, std::uint32_t n) noexcept {
  if (short_alu(op, f, to, a, n)) {
    return;
  }
  if ((op == alu_op::add || op == alu_op::sub) && n != 0U) {
    // The flags are the same, except for 0.
    const alu_op opposite = op == alu_op::add ? alu_op::sub : alu_op::add;
    if (short_alu(opposite, f, to, a, 0U - n)) {
      return;
    }
    if (!immediate(n)) {
      const bool negative = n >= 4096U || f == flags::set;
      if (negative) {
        op = opposite;
        n = 0U - n;
      }
      if (!immediate(n)) {
        RELOCO_ASSERT(n < 4096U && f != flags::set, "thumb: a number that cannot be added");
        plain(op == alu_op::add ? 0xF200U : 0xF2A0U, a, to, n);
        return;
      }
    }
  }
  modified(0xF000U | static_cast<unsigned>(op) << 5U | (f == flags::set ? 0x10U : 0U), a, to, n);
}

MICROJIT_API void encoder::compare(reg a, shifted b) noexcept {
  if (b.amount != 0U) {
    with_shift(0xEBB0, a, reg::pc, b);
  } else if (low(a) && low(b.r)) {
    put16(0x4280U | number(b.r) << 3U | number(a));
  } else {
    put16(0x4500U | (number(a) & 8U) << 4U | number(b.r) << 3U | (number(a) & 7U));
  }
}

MICROJIT_API void encoder::compare(reg a, std::uint32_t n) noexcept {
  if (low(a) && n < 256U) {
    put16(0x2800U | number(a) << 8U | n);
  } else if (immediate(n)) {
    modified(0xF1B0, a, reg::pc, n);
  } else {
    modified(0xF110, a, reg::pc, 0U - n);
  }
}

MICROJIT_API void encoder::test(reg a, reg b) noexcept {
  if (low(a) && low(b)) {
    put16(0x4200U | number(b) << 3U | number(a));
  } else {
    with_shift(0xEA10, a, reg::pc, shifted{b});
  }
}

MICROJIT_API void encoder::shift(shift_op op, flags f, reg to, reg from, std::uint8_t amount) noexcept {
  if (op != shift_op::ror && amount != 0U && low(to) && low(from) && short_fits(f)) {
    put16(static_cast<unsigned>(op) << 11U | unsigned{amount} << 6U | number(from) << 3U | number(to));
  } else {
    with_shift(f == flags::set ? 0xEA50U : 0xEA40U, reg::pc, to, shifted{from, op, amount});
  }
}

MICROJIT_API void encoder::shift(shift_op op, flags f, reg to, reg from, reg amount) noexcept {
  if (to == from && low(to) && low(amount) && short_fits(f)) {
    const unsigned code = op == shift_op::ror ? 7U : 2U + static_cast<unsigned>(op);
    put16(0x4000U | code << 6U | number(amount) << 3U | number(to));
  } else {
    three(0xFA00U | static_cast<unsigned>(op) << 5U | (f == flags::set ? 0x10U : 0U), from, 0xF000, to, amount);
  }
}

MICROJIT_API void encoder::multiply(flags f, reg to, reg a, reg b) noexcept {
  RELOCO_ASSERT(f != flags::set, "thumb: the flags of a product");
  if (to == a) {
    std::swap(a, b);
  }
  if (to == b && low(to) && low(a) && short_fits(f)) {
    put16(0x4340U | number(a) << 3U | number(to));
  } else {
    three(0xFB00, a, 0xF000, to, b);
  }
}

MICROJIT_API void encoder::bits(bit_op op, reg to, reg from) noexcept {
  if ((op == bit_op::rev || op == bit_op::rev16) && low(to) && low(from)) {
    put16((op == bit_op::rev ? 0xBA00U : 0xBA40U) | number(from) << 3U | number(to));
    return;
  }
  const auto code = static_cast<unsigned>(op);
  three(0xFA00U | (code & 0xF0U), from, 0xF080U | (code & 15U) << 4U, to, from);
}

MICROJIT_API void encoder::extend(access how, reg to, reg from) noexcept {
  RELOCO_ASSERT(how != access::w32, "thumb: extension from fewer than 32 bits");
  const bool is_signed = how >= access::s8;
  const bool byte = how == access::s8 || how == access::u8;
  if (low(to) && low(from)) {
    put16(0xB200U | (is_signed ? 0U : 0x80U) | (byte ? 0x40U : 0U) | number(from) << 3U | number(to));
  } else {
    three(0xFA00U | (byte ? 0x40U : 0U) | (is_signed ? 0U : 0x10U), reg::pc, 0xF080, to, from);
  }
}

MICROJIT_API void encoder::extract(bool is_signed, reg to, reg from, unsigned first, unsigned count) noexcept {
  RELOCO_ASSERT(first < 32U && count > 0U && count <= 32U - first, "thumb: bits that a register does not have");
  put32((is_signed ? 0xF340U : 0xF3C0U) | number(from),
        (first >> 2U) << 12U | number(to) << 8U | (first & 3U) << 6U | (count - 1U));
}

MICROJIT_API void encoder::insert(reg to, reg from, unsigned first, unsigned count) noexcept {
  RELOCO_ASSERT(first < 32U && count > 0U && count <= 32U - first, "thumb: bits that a register does not have");
  put32(0xF360U | number(from), (first >> 2U) << 12U | number(to) << 8U | (first & 3U) << 6U | (first + count - 1U));
}

// --- Memory ---

MICROJIT_API void encoder::at_offset(access how, bool loads, reg r, reg base, std::int32_t offset) noexcept {
  RELOCO_ASSERT(reaches(offset), "thumb: too far from the base");
  const bool is_signed = how >= access::s8;
  RELOCO_ASSERT(loads || !is_signed, "thumb: a store has no sign");
  const unsigned size = static_cast<unsigned>(how) & 3U;
  const unsigned load_bit = loads ? 1U : 0U;
  const auto distance = static_cast<unsigned>(offset < 0 ? -offset : offset);
  if (offset >= 0 && !is_signed && low(r) && distance % (1U << size) == 0U) {
    const unsigned scaled = distance >> size;
    if (base == reg::sp && how == access::w32 && scaled < 256U) {
      put16(0x9000U | load_bit << 11U | number(r) << 8U | scaled);
      return;
    }
    if (low(base) && scaled < 32U) {
      const unsigned code = how == access::w32 ? 0x6000U : how == access::u8 ? 0x7000U : 0x8000U;
      put16(code | load_bit << 11U | scaled << 6U | number(base) << 3U | number(r));
      return;
    }
  }
  const unsigned first = 0xF800U | (is_signed ? 0x100U : 0U) | size << 5U | load_bit << 4U | number(base);
  if (offset >= 0) {
    put32(first | 0x80U, number(r) << 12U | distance);
  } else {
    put32(first, number(r) << 12U | 0xC00U | distance);
  }
}

MICROJIT_API void encoder::at_index(access how, bool loads, reg r, reg base, reg index, std::uint8_t shift) noexcept {
  RELOCO_ASSERT(shift <= 3U, "thumb: an index is shifted by 3 at most");
  const bool is_signed = how >= access::s8;
  RELOCO_ASSERT(loads || !is_signed, "thumb: a store has no sign");
  const unsigned size = static_cast<unsigned>(how) & 3U;
  if (shift == 0U && low(r) && low(base) && low(index)) {
    unsigned code = 0;
    if (is_signed) {
      code = how == access::s8 ? 3U : 7U;
    } else {
      code = (loads ? 4U : 0U) + (how == access::w32 ? 0U : how == access::u16 ? 1U : 2U);
    }
    put16(0x5000U | code << 9U | number(index) << 6U | number(base) << 3U | number(r));
    return;
  }
  put32(0xF800U | (is_signed ? 0x100U : 0U) | size << 5U | (loads ? 0x10U : 0U) | number(base),
        number(r) << 12U | unsigned{shift} << 4U | number(index));
}

MICROJIT_API void encoder::pair(unsigned first, reg a, reg b, reg base, std::int32_t offset) noexcept {
  RELOCO_ASSERT(pair_reaches(offset), "thumb: too far from the base");
  const auto distance = static_cast<unsigned>(offset < 0 ? -offset : offset);
  put32(first | 0x100U | (offset < 0 ? 0U : 0x80U) | number(base), number(a) << 12U | number(b) << 8U | distance / 4U);
}

MICROJIT_API void encoder::push(reg_list list) noexcept {
  RELOCO_ASSERT(!list.empty() && !list.has(reg::sp) && !list.has(reg::pc), "thumb: registers that cannot be pushed");
  const unsigned bits = list.bits;
  const unsigned lr = 1U << number(reg::lr);
  if ((bits & ~(lr | 0xFFU)) == 0U) {
    put16(0xB400U | (list.has(reg::lr) ? 0x100U : 0U) | (bits & 0xFFU));
  } else if ((bits & (bits - 1U)) == 0U) {
    put32(0xF84D, reloco::trailing_zeros(std::uint32_t{bits}) << 12U | 0xD04U); // a list has at least two
  } else {
    put32(0xE92D, bits);
  }
}

MICROJIT_API void encoder::pop(reg_list list) noexcept {
  RELOCO_ASSERT(!list.empty() && !list.has(reg::sp) && !(list.has(reg::pc) && list.has(reg::lr)),
                "thumb: registers that cannot be popped");
  const unsigned bits = list.bits;
  const unsigned pc = 1U << number(reg::pc);
  if ((bits & ~(pc | 0xFFU)) == 0U) {
    put16(0xBC00U | (list.has(reg::pc) ? 0x100U : 0U) | (bits & 0xFFU));
  } else if ((bits & (bits - 1U)) == 0U) {
    put32(0xF85D, reloco::trailing_zeros(std::uint32_t{bits}) << 12U | 0xB04U);
  } else {
    put32(0xE8BD, bits);
  }
}

// --- Control ---

MICROJIT_API void encoder::if_then(cond c, unsigned then, unsigned otherwise) noexcept {
  RELOCO_ASSERT(conditional_ == 0U && then > 0U && then <= 4U && otherwise <= 4U - then,
                "thumb: 1 to 4 instructions at a time");
  // A bit for each instruction after the first, the lowest one of its condition, and then a 1.
  const unsigned same = static_cast<unsigned>(c) & 1U;
  unsigned mask = 0;
  unsigned bit = 8;
  for (unsigned i = 1; i < then; ++i, bit /= 2U) {
    mask |= same * bit;
  }
  for (unsigned i = 0; i < otherwise; ++i, bit /= 2U) {
    mask |= (same ^ 1U) * bit;
  }
  put16(0xBF00U | static_cast<unsigned>(c) << 4U | mask | bit);
  conditional_ = then + otherwise;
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
  RELOCO_ASSERT(conditional_ == 0U, "thumb: a jump into an if_then");
  RELOCO_ASSERT(labels_[l.index] == unbound, "thumb: a label is bound once");
  labels_[l.index] = static_cast<std::uint32_t>(code_.size());
}

MICROJIT_API void encoder::align(std::size_t size) noexcept {
  while (!failed_ && code_.size() % size != 0U) {
    trap();
  }
}

MICROJIT_API void encoder::branch(fixup::kind what, unsigned condition, label l, bool always_long) noexcept {
  if (failed_) {
    return;
  }
  RELOCO_ASSERT(conditional_ == 0U, "thumb: a jump in an if_then");
  const std::uint32_t target = labels_[l.index];
  if (target != unbound && !always_long) {
    // Distances count from the instruction after the next.
    const std::uint32_t back = static_cast<std::uint32_t>(code_.size()) + 4U - target;
    if (what == fixup::kind::jump && back <= 2048U) {
      put16(0xE000U | ((0U - back) >> 1U & 0x7FFU));
      return;
    }
    if (what == fixup::kind::conditional && back <= 256U) {
      put16(0xD000U | condition << 8U | ((0U - back) >> 1U & 0xFFU));
      return;
    }
  }
  if (!fixups_.try_push_back(fixup{what, static_cast<std::uint32_t>(code_.size()), l})) {
    failed_ = true;
  }
  put32(0xF000U | (what == fixup::kind::conditional ? condition << 6U : 0U), what == fixup::kind::conditional ? 0x8000U
                                                                             : what == fixup::kind::jump ? 0x9000U
                                                                                                         : 0xD000U);
}

MICROJIT_API void encoder::address_after(reg to, std::uint32_t bytes) noexcept {
  // It counts from the multiple of 4 before the instruction after the next.
  const std::uint32_t n = bytes - 4U + static_cast<std::uint32_t>(code_.size() % 4U);
  put32(0xF20F, (n >> 8U) << 12U | number(to) << 8U | (n & 0xFFU));
}

MICROJIT_API void encoder::load_word(reg to, label from) noexcept {
  if (failed_) {
    return;
  }
  if (!fixups_.try_push_back(fixup{fixup::kind::word, static_cast<std::uint32_t>(code_.size()), from})) {
    failed_ = true;
  }
  put32(0xF8DF, number(to) << 12U);
}

MICROJIT_API unsigned encoder::read(std::size_t at) const noexcept {
  return unsigned{code_[at]} | unsigned{code_[at + 1U]} << 8U;
}

MICROJIT_API void encoder::write(std::size_t at, unsigned bits) noexcept {
  code_[at] = static_cast<std::uint8_t>(bits & 0xFFU);
  code_[at + 1U] = static_cast<std::uint8_t>(bits >> 8U & 0xFFU);
}

/** @brief False if @p target is too far away. */
MICROJIT_API bool encoder::resolve(const fixup &f, std::uint32_t target) noexcept {
  const std::size_t at = f.at;
  const unsigned first = read(at);
  const unsigned second = read(at + 2U);
  if (f.what == fixup::kind::word) {
    // From the multiple of 4 before the instruction after the next. What is before that wraps, to a great distance.
    const std::uint32_t away = target - (f.at & ~std::uint32_t{3}) - 4U;
    if (away > 4095U) {
      return false;
    }
    write(at + 2U, second | away);
    return true;
  }
  const std::int64_t apart = std::int64_t{target} - std::int64_t{f.at} - 4;
  const auto distance = static_cast<std::uint32_t>(apart); // a negative one in two's complement
  const unsigned sign = distance >> 31U;
  const unsigned eleven = distance >> 1U & 0x7FFU;
  if (f.what == fixup::kind::conditional) {
    if (apart < -(1 << 20) || apart >= 1 << 20) {
      return false;
    }
    write(at, first | sign << 10U | (distance >> 12U & 0x3FU));
    write(at + 2U, second | (distance >> 18U & 1U) << 13U | (distance >> 19U & 1U) << 11U | eleven);
    return true;
  }
  // Two more bits, stored as whether they are the same as the sign.
  const unsigned j1 = (distance >> 23U & 1U) ^ sign ^ 1U;
  const unsigned j2 = (distance >> 22U & 1U) ^ sign ^ 1U;
  write(at, first | sign << 10U | (distance >> 12U & 0x3FFU));
  write(at + 2U, second | j1 << 13U | j2 << 11U | eleven);
  return true;
}

MICROJIT_API reloco::result<void> encoder::try_finish() noexcept {
  if (failed_) {
    return reloco::unexpected(reloco::error::allocation_failed);
  }
  for (std::size_t i = 0; i < fixups_.size(); ++i) {
    const fixup f = fixups_[i];
    const std::uint32_t target = labels_[f.to.index];
    if (target == unbound) {
      return reloco::unexpected(reloco::error::invalid_argument);
    }
    if (!resolve(f, target)) {
      return reloco::unexpected(reloco::error::out_of_range);
    }
  }
  fixups_.clear();
  return {};
}
