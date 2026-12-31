// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file encoder.ipp
 * @brief Out-of-line bodies for `encoder.hpp`, which includes this inside `namespace microjit::arch::riscv`.
 */

MICROJIT_API void encoder::put(std::uint32_t instruction) noexcept {
  if (failed_) {
    return;
  }
  if (code_.size() >= most_code) {
    failed_ = true;
    return;
  }
  for (unsigned shift = 0; shift < 32U; shift += 8U) {
    if (!code_.try_push_back(static_cast<std::uint8_t>(instruction >> shift & 0xFFU))) {
      failed_ = true;
      return;
    }
  }
}

namespace detail {

[[nodiscard]] constexpr std::int64_t sign_extend(std::uint64_t n, unsigned bits) noexcept {
  const std::uint64_t sign = std::uint64_t{1} << (bits - 1U);
  const std::uint64_t low = n & reloco::low_bits<std::uint64_t>(bits);
  return static_cast<std::int64_t>((low ^ sign) - sign);
}

} // namespace detail

MICROJIT_API void encoder::load_short(reg to, std::int64_t n) noexcept {
  if (is_small(n)) {
    alu(op_imm::add, to, reg::zero, n);
    return;
  }
  // The second instruction adds a number with a sign, so the first may have to give more.
  const std::int64_t low = detail::sign_extend(static_cast<std::uint64_t>(n), 12);
  put(0x37U | (low_bits(n - low, 32) & 0xFFFFF000U) | rd(to)); // lui
  if (low != 0) {
    alu(registers_ == width::w64 ? op_imm::addw : op_imm::add, to, to, low);
  }
}

MICROJIT_API void encoder::load_immediate(reg to, std::uint64_t n) noexcept {
  const auto fits = [](std::uint64_t x) { return static_cast<std::uint64_t>(detail::sign_extend(x, 32)) == x; };
  if (registers_ == width::w32 || fits(n)) {
    load_short(to, detail::sign_extend(n, 32));
    return;
  }
  // Zeros at the top, and ones below them or a short number: shifted in from above.
  if (n >> 63U == 0U) {
    unsigned zeros = 1;
    while ((n << zeros) >> 63U == 0U) {
      ++zeros;
    }
    const std::uint64_t shifted = n << zeros | reloco::low_bits<std::uint64_t>(zeros);
    if (fits(shifted)) {
      load_short(to, detail::sign_extend(shifted, 32));
      shift(shift_op::srl, to, to, zeros);
      return;
    }
  }
  // From the lowest bits up: 12 bits to add, and how far what is above them is shifted.
  struct step {
    unsigned left = 0;
    std::int64_t low = 0;
  };
  reloco::array<step, 4> steps{};
  std::size_t count = 0;
  while (!fits(n)) {
    step &s = steps[count++];
    s.low = detail::sign_extend(n, 12);
    n -= static_cast<std::uint64_t>(s.low);
    s.left = reloco::trailing_zeros(n);
    n = static_cast<std::uint64_t>(detail::sign_extend(n >> s.left, 64U - s.left));
  }
  load_short(to, detail::sign_extend(n, 32));
  while (count > 0U) {
    const step s = steps[--count];
    shift(shift_op::sll, to, to, s.left);
    if (s.low != 0) {
      alu(op_imm::add, to, to, s.low);
    }
  }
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
  RELOCO_ASSERT(labels_[l.index] == unbound, "riscv: a label is bound once");
  labels_[l.index] = static_cast<std::uint32_t>(code_.size());
}

MICROJIT_API void encoder::align(std::size_t bytes) noexcept {
  while (!failed_ && code_.size() % bytes != 0U) {
    trap();
  }
}

MICROJIT_API void encoder::refer(fixup::kind what, label l) noexcept {
  if (!failed_ && !fixups_.try_push_back(fixup{what, static_cast<std::uint32_t>(code_.size()), l})) {
    failed_ = true;
  }
}

MICROJIT_API void encoder::branch(cond c, reg a, reg b, label l) noexcept {
  if (failed_) {
    return;
  }
  const std::uint32_t target = labels_[l.index];
  const bool is_near = target == unbound ? distance_ == distance::near : code_.size() - target <= 4096U;
  if (is_near) {
    branch_over(c, a, b, l);
    return;
  }
  put(0x463U | static_cast<std::uint32_t>(riscv::negate(c)) << 12U | rs2(b) | rs1(a)); // over the next one
  jump(l);
}

MICROJIT_API void encoder::go(reg link, reg other, label l) noexcept {
  if (distance_ == distance::near) {
    refer(fixup::kind::jump, l);
    put(0x6FU | rd(link));
    return;
  }
  refer(fixup::kind::far, l);
  put(0x17U | rd(other)); // auipc
  put(0x67U | rs1(other) | rd(link));
}

/** @brief False if @p target is too far away. */
MICROJIT_API bool encoder::resolve(const fixup &f, std::uint32_t target) noexcept {
  const std::int64_t apart = std::int64_t{target} - std::int64_t{f.at};
  const std::uint32_t d = low_bits(apart, 32);
  switch (f.what) {
  case fixup::kind::branch:
    if (apart < -4096 || apart >= 4096) {
      return false;
    }
    patch(f.at, (d >> 12U & 1U) << 31U | (d >> 5U & 0x3FU) << 25U | (d >> 1U & 0xFU) << 8U | (d >> 11U & 1U) << 7U);
    return true;
  case fixup::kind::jump:
    if (apart < -(1 << 20) || apart >= 1 << 20) {
      return false;
    }
    patch(f.at, (d >> 20U & 1U) << 31U | (d >> 1U & 0x3FFU) << 21U | (d >> 11U & 1U) << 20U | (d & 0xFF000U));
    return true;
  case fixup::kind::far:
    // The second instruction adds a number with a sign.
    patch(f.at, low_bits(apart + 0x800, 32) & 0xFFFFF000U);
    patch(std::size_t{f.at} + 4U, (d & 0xFFFU) << 20U);
    return true;
  }
  return false;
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
