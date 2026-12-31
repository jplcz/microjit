// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file encoder.ipp
 * @brief Out-of-line bodies for `encoder.hpp`, which includes this inside `namespace microjit::arch::aarch64`.
 */

/**
 * It is a pattern of 2, 4, 8, 16, 32 or 64 bits, over and over. The pattern is a row of ones, turned to the right; it
 * has at least one 1 and one 0.
 */
MICROJIT_API reloco::optional<std::uint32_t> logic_immediate(width w, std::uint64_t n) noexcept {
  if (w == width::w32) {
    n = (n & 0xFFFFFFFFU) | n << 32U;
  }
  if (n == 0U || ~n == 0U) {
    return reloco::nullopt;
  }
  unsigned size = 64;
  while (size > 2U) {
    const unsigned half = size / 2U;
    const std::uint64_t mask = (std::uint64_t{1} << half) - 1U;
    if (((n ^ n >> half) & mask) != 0U) {
      break;
    }
    size = half;
  }
  const auto mask = reloco::low_bits<std::uint64_t>(size);
  const std::uint64_t pattern = n & mask;
  // Turn it until the ones are at the bottom: past those that are there, and then to the first of the row.
  const unsigned low_ones = reloco::trailing_zeros(~pattern);
  const std::uint64_t rest = low_ones >= size ? 0U : pattern >> low_ones;
  const unsigned start = low_ones == 0U ? reloco::trailing_zeros(pattern)
                         : rest == 0U   ? 0U
                                        : low_ones + reloco::trailing_zeros(rest);
  const std::uint64_t turned = start == 0U ? pattern : ((pattern >> start) | pattern << (size - start)) & mask;
  if ((turned & (turned + 1U)) != 0U) {
    return reloco::nullopt;
  }
  const unsigned ones = reloco::trailing_zeros(~turned);
  const unsigned right = (size - start) % size;
  const unsigned length = (0U - 2U * size) & 0x3FU; // 1s above the size, and then a 0
  return (size == 64U ? 1U << 12U : 0U) | right << 6U | ((length | (ones - 1U)) & 0x3FU);
}

namespace detail {

/** @brief 12 bits, or 12 bits above 12 zeros. */
[[nodiscard]] constexpr bool is_sum_immediate(std::uint64_t n) noexcept {
  return n < 0x1000U || (n < 0x1000000U && (n & 0xFFFU) == 0U);
}
[[nodiscard]] constexpr std::uint64_t cut(width w, std::uint64_t n) noexcept {
  return w == width::w32 ? n & 0xFFFFFFFFU : n;
}

} // namespace detail

MICROJIT_API bool can_add(width w, std::uint64_t n) noexcept {
  return detail::is_sum_immediate(detail::cut(w, n)) || detail::is_sum_immediate(detail::cut(w, 0U - n));
}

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

MICROJIT_API void encoder::sum(sum_op op, width w, reg to, reg a, std::uint64_t n) noexcept {
  unsigned code = static_cast<unsigned>(op);
  n = detail::cut(w, n);
  if (!detail::is_sum_immediate(n)) {
    n = detail::cut(w, 0U - n);
    code ^= 2U; // the opposite, whose flags are the same as n is not 0
  }
  RELOCO_ASSERT(detail::is_sum_immediate(n), "aarch64: a number that cannot be added");
  const bool upper = n >= 0x1000U;
  const auto bits = static_cast<std::uint32_t>(upper ? n >> 12U : n);
  put(0x11000000U | code << 29U | size(w) | (upper ? 1U << 22U : 0U) | bits << 10U | rn(a) | number(to));
}

MICROJIT_API void encoder::logic(logic_op op, width w, reg to, reg a, std::uint64_t n) noexcept {
  const unsigned code = static_cast<unsigned>(op);
  const reloco::optional<std::uint32_t> bits = logic_immediate(w, n);
  RELOCO_ASSERT(bits && code % 2U == 0U, "aarch64: a number that is no logic_immediate");
  put(0x12000000U | code / 2U << 29U | size(w) | bits.value() << 10U | rn(a) | number(to));
}

MICROJIT_API void encoder::move_immediate(reg to, std::uint64_t n) noexcept {
  // Parts that are all 0 or all 1 can come with the first instruction.
  unsigned zeros = 0;
  unsigned ones = 0;
  for (unsigned at = 0; at < 64U; at += 16U) {
    zeros += (n >> at & 0xFFFFU) == 0U ? 1U : 0U;
    ones += (n >> at & 0xFFFFU) == 0xFFFFU ? 1U : 0U;
  }
  if (zeros < 3U && ones < 3U) {
    if (logic_immediate(width::w64, n)) {
      logic(logic_op::orr, width::w64, to, reg::zr, n);
      return;
    }
    if (n <= 0xFFFFFFFFU) {
      if (logic_immediate(width::w32, n)) {
        logic(logic_op::orr, width::w32, to, reg::zr, n);
        return;
      }
      if ((n >> 16U) == 0xFFFFU || (n & 0xFFFFU) == 0xFFFFU) {
        const bool upper = (n & 0xFFFFU) == 0xFFFFU;
        const auto part = static_cast<std::uint32_t>(~n >> (upper ? 16U : 0U) & 0xFFFFU);
        put(0x12800000U | (upper ? 1U << 21U : 0U) | part << 5U | number(to)); // movn, of 32 bits
        return;
      }
    }
  }
  const bool inverted = ones > zeros;
  const std::uint64_t filler = inverted ? 0xFFFFU : 0U;
  bool first = true;
  for (unsigned at = 0; at < 64U; at += 16U) {
    const std::uint64_t part = n >> at & 0xFFFFU;
    if (part == filler) {
      continue;
    }
    const std::uint32_t place = at / 16U << 21U | number(to);
    if (first) {
      const auto bits = static_cast<std::uint32_t>(inverted ? part ^ 0xFFFFU : part);
      put((inverted ? 0x92800000U : 0xD2800000U) | bits << 5U | place); // movn, movz
    } else {
      put(0xF2800000U | static_cast<std::uint32_t>(part) << 5U | place); // movk
    }
    first = false;
  }
  if (first) {
    put((inverted ? 0x92800000U : 0xD2800000U) | number(to));
  }
}

MICROJIT_API void encoder::shift(shift_op op, width w, reg to, reg from, unsigned amount) noexcept {
  const unsigned last = w == width::w64 ? 63U : 31U;
  RELOCO_ASSERT(amount <= last, "aarch64: a shift by more than there is");
  switch (op) {
  case shift_op::lsl:
    bit_field(false, w, to, from, (0U - amount) & last, last - amount);
    return;
  case shift_op::lsr:
  case shift_op::asr:
    bit_field(op == shift_op::asr, w, to, from, amount, last);
    return;
  case shift_op::ror:
    put(0x13800000U | size(w) | (w == width::w64 ? 1U << 22U : 0U) | rm(from) | amount << 10U | rn(from) | number(to));
    return;
  }
}

namespace detail {

/** @brief The bits for the size, and for what a load does with it. */
[[nodiscard]] constexpr std::uint32_t access_bits(access how, bool loads) noexcept {
  const bool is_signed = how >= access::s8;
  return (static_cast<std::uint32_t>(how) & 3U) << 30U | (!loads ? 0U : is_signed ? 2U : 1U) << 22U;
}

} // namespace detail

MICROJIT_API void encoder::at_offset(access how, bool loads, reg r, reg base, std::int64_t offset) noexcept {
  RELOCO_ASSERT(reaches(how, offset), "aarch64: an offset that is too great");
  const std::uint32_t common = detail::access_bits(how, loads) | rn(base) | number(r);
  const auto bytes = static_cast<std::uint64_t>(offset);
  const std::uint64_t each = size_of(how);
  if (offset >= 0 && bytes % each == 0U) {
    put(0x39000000U | common | static_cast<std::uint32_t>(bytes / each) << 10U);
    return;
  }
  put(0x38000000U | common | static_cast<std::uint32_t>(bytes & 0x1FFU) << 12U);
}

MICROJIT_API void encoder::at_index(access how, bool loads, reg r, reg base, reg index, part of, bool scaled) noexcept {
  put(0x38200800U | detail::access_bits(how, loads) | rm(index) | static_cast<unsigned>(of) << 13U |
      (scaled ? 1U << 12U : 0U) | rn(base) | number(r));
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
  RELOCO_ASSERT(labels_[l.index] == unbound, "aarch64: a label is bound once");
  labels_[l.index] = static_cast<std::uint32_t>(code_.size());
}

MICROJIT_API void encoder::align(std::size_t bytes) noexcept {
  while (!failed_ && code_.size() % bytes != 0U) {
    trap();
  }
}

MICROJIT_API void encoder::refer(std::uint32_t instruction, label l) noexcept {
  if (failed_) {
    return;
  }
  if (!fixups_.try_push_back(fixup{static_cast<std::uint32_t>(code_.size()), l})) {
    failed_ = true;
  }
  put(instruction);
}

/** @brief False if @p target is too far away. */
MICROJIT_API bool encoder::resolve(const fixup &f, std::uint32_t target) noexcept {
  const std::size_t at = f.at;
  std::uint32_t instruction = 0;
  for (std::size_t i = 0; i < 4U; ++i) {
    instruction |= std::uint32_t{code_[at + i]} << 8U * i;
  }
  const std::int64_t apart = (std::int64_t{target} - std::int64_t{f.at}) / 4;
  const auto distance = static_cast<std::uint32_t>(apart); // a negative one in two's complement
  if ((instruction & 0x7C000000U) == 0x14000000U) {        // b and bl, which reach all of the code
    instruction |= distance & 0x3FFFFFFU;
  } else {
    if (apart < -(1 << 18) || apart >= 1 << 18) {
      return false;
    }
    instruction |= (distance & 0x7FFFFU) << 5U;
  }
  for (std::size_t i = 0; i < 4U; ++i) {
    code_[at + i] = static_cast<std::uint8_t>(instruction >> 8U * i & 0xFFU);
  }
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
