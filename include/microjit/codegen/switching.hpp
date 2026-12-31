// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file switching.hpp
 * @brief How code generators compile `switch`: with comparisons, and with tables where the numbers are close together.
 *
 * A table is a row of jumps, all of the same size, into which the code jumps. It takes no addresses, so there is
 * nothing to relocate, and it is code like any other for the encoder.
 */

#include <microjit/detail/compat.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/type.hpp>

#include <reloco/allocator.hpp>
#include <reloco/array.hpp>
#include <reloco/bit_ops.hpp>
#include <reloco/error.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/span.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>

namespace microjit::codegen::detail {

/** @brief The part of a table of jumps that code generators need to know. */
struct jump_table {
  std::uint64_t first = 0;   ///< The number of the first entry.
  std::uint32_t entries = 0; ///< At most `switch_writer::most_entries`.
  bool complete = false;     ///< The value cannot be outside of it.
};

/**
 * @brief Generates one `switch`.
 *
 * The numbers are searched by halves until few are left, or a table can have the rest. `Generator` has:
 *
 * - `reg switched(in)`: the value in a register, which stays as it is until control leaves the instruction;
 * - `jump_if_equal(r, t, n, l)` and `jump_if_below(r, t, n, l)`, which compare it with a number;
 * - `jump_into(r, t, table, l)`: jumps to the entry for the value, which follows, or to `l` if there is none;
 * - `table_entry(l)`: a jump of the size of an entry;
 * - `label_of(in, at)`: where to jump for the target that is the operand `at`; and what `br` uses.
 */
template <class Generator, class Label> class RELOCO_OWNER switch_writer {
public:
  static constexpr std::uint32_t most_entries = 256;
  static constexpr std::size_t fewest_in_table = 5;
  static constexpr std::size_t most_compared = 3;
  static constexpr std::uint64_t most_spread = 3; ///< Entries for each case.

  switch_writer(Generator &g RELOCO_LIFETIMEBOUND, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : g_(g), places_(alloc) {}

  [[nodiscard]] reloco::result<void> try_write(const ir::function &f, const ir::instruction &in) noexcept {
    const reloco::span<const std::uint32_t> words = f.operands(in);
    for (std::size_t at = ir::next_case(words, 1); at < words.size(); at = ir::next_case(words, at)) {
      RELOCO_RETURN_IF_ERROR(places_.try_push_back(static_cast<std::uint32_t>(at)));
    }
    if (places_.empty()) {
      g_.go_to(in, 1);
      return {};
    }
    const auto r = g_.switched(in);
    const Label otherwise = g_.label_of(in, 1);
    // Halves of halves, of at most 2^16 cases: there are never more than 16 to come.
    reloco::array<part, 24> parts{};
    std::size_t waiting = 1;
    parts[0] = part{0, places_.size(), Label{}, false};
    while (waiting > 0U) {
      const part p = parts[--waiting];
      g_.between_instructions();
      if (p.is_target) {
        g_.e_.bind(p.start);
      }
      const jump_table table = table_for(words, in.of, p);
      if (table.entries > 0U) {
        g_.jump_into(r, in.of, table, otherwise);
        std::size_t k = p.first;
        for (std::uint32_t i = 0; i < table.entries; ++i) {
          const bool has_case = number(words, k) == table.first + i;
          const Label to = has_case ? g_.label_of(in, places_[k]) : otherwise;
          g_.table_entry(to);
          if (has_case && k < p.end - 1U) {
            ++k;
          }
        }
        g_.after_jump();
        continue;
      }
      if (p.end - p.first > most_compared) {
        const std::size_t middle = p.first + (p.end - p.first) / 2U;
        const Label lower = g_.e_.new_label();
        g_.jump_if_below(r, in.of, number(words, middle), lower);
        parts[waiting++] = part{p.first, middle, lower, true};
        parts[waiting++] = part{middle, p.end, Label{}, false};
        continue;
      }
      for (std::size_t k = p.first; k < p.end; ++k) {
        const Label to = g_.label_of(in, places_[k]);
        g_.jump_if_equal(r, in.of, number(words, k), to);
      }
      if (waiting == 0U) {
        g_.go_to(in, 1);
      } else {
        g_.e_.jump(otherwise);
        g_.after_jump();
      }
    }
    return {};
  }

private:
  /** @brief Cases that are left when control is at `start`, or just goes on to here. */
  struct part {
    std::size_t first = 0;
    std::size_t end = 0;
    Label start{};
    bool is_target = false;
  };

  [[nodiscard]] std::uint64_t number(reloco::span<const std::uint32_t> words, std::size_t k) const noexcept {
    return ir::case_number(words, places_[k]);
  }

  /** @brief Without entries if a table does not pay. */
  [[nodiscard]] jump_table table_for(reloco::span<const std::uint32_t> words, ir::type t,
                                     const part &p) const noexcept {
    const std::size_t count = p.end - p.first;
    if (count < fewest_in_table) {
      return {};
    }
    std::uint64_t first = number(words, p.first);
    const std::uint64_t last = number(words, p.end - 1U);
    if (first < fewest_in_table && last < most_entries) {
      first = 0; // saves subtracting it
    }
    if (last - first >= most_entries || (last - first) / most_spread >= count) {
      return {};
    }
    const bool complete = first == 0U && last == reloco::low_bits<std::uint64_t>(ir::integer_bits(t));
    return jump_table{first, static_cast<std::uint32_t>(last - first) + 1U, complete};
  }

  Generator &g_;
  reloco::vector<std::uint32_t> places_; ///< Of the target of each case.
};

/** @brief Generates the `switch` @p in of @p f with @p g. */
template <class Label, class Generator>
[[nodiscard]] reloco::result<void> try_write_switch(Generator &g, const ir::function &f, const ir::instruction &in,
                                                    reloco::allocator_ref alloc) noexcept {
  switch_writer<Generator, Label> writer(g, alloc);
  return writer.try_write(f, in);
}

} // namespace microjit::codegen::detail
