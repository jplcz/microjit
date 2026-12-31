// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file stack_areas.hpp
 * @brief Where the `stack_slot`s of a function are in its frame, for the code generators of all targets.
 */

#include <microjit/ir/module.hpp>

#include <reloco/allocator.hpp>
#include <reloco/error.hpp>
#include <reloco/int_ops.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>

namespace microjit::codegen {

class RELOCO_OWNER stack_areas {
public:
  explicit stack_areas(reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : offsets_(alloc) {}

  /**
   * @brief Puts the slots of @p f behind the first @p words of its frame, and returns how many words there are then.
   *
   * `out_of_range` if that is more than any target allows.
   */
  [[nodiscard]] reloco::result<std::size_t> try_arrange(const ir::function &f, std::size_t words,
                                                        std::size_t word_bytes) noexcept {
    constexpr std::size_t most = std::size_t{1} << 28U;
    std::size_t end = RELOCO_TRY(reloco::checked_mul(words, word_bytes));
    offsets_.clear();
    next_ = 0;
    alignment_ = 0;
    for (std::uint32_t i = f.blocks()[0].first; i != ir::handle<void>::none; i = f.instructions()[i].next) {
      const ir::instruction in = f.instructions()[i];
      if (in.op != ir::opcode::stack_slot) {
        continue;
      }
      const std::size_t size = f.operands(in)[0];
      const std::size_t alignment = f.operands(in)[1];
      const std::size_t start =
          RELOCO_TRY(reloco::checked_add(end, alignment - std::size_t{1})) / alignment * alignment;
      end = RELOCO_TRY(reloco::checked_add(start, size));
      if (end > most) {
        return reloco::unexpected(reloco::error::out_of_range);
      }
      alignment_ = alignment_ < alignment ? alignment : alignment_;
      RELOCO_RETURN_IF_ERROR(offsets_.try_push_back(static_cast<std::uint32_t>(start)));
    }
    return end / word_bytes + (end % word_bytes != 0U ? 1U : 0U);
  }

  /** @brief The greatest that a slot needs, or 0 if there is none. */
  [[nodiscard]] std::size_t alignment() const noexcept { return alignment_; }

  /** @brief How far from sp the next slot is, in the order in which the instructions are. */
  [[nodiscard]] std::uint32_t take() noexcept { return offsets_[next_++]; }

private:
  reloco::vector<std::uint32_t> offsets_;
  std::size_t next_ = 0;
  std::size_t alignment_ = 0;
};

} // namespace microjit::codegen
