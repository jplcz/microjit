// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file allocation.hpp
 * @brief Where the values of a function live: register allocation for any target.
 *
 * A linear scan. The blocks are put in order, each value gets one interval from its definition to its last use, widened
 * over the loops it lives through, and one home for all of it: a register or a stack slot. The time is nearly linear in
 * the size of the function.
 *
 * Slow blocks come after the normal ones, and exit blocks last. A slow block runs while values of the main code are
 * alive, which its registers do not respect: it has to save those in `changed_by` and restore them. Slots need no such
 * care.
 */

#include <microjit/codegen/selection.hpp>
#include <microjit/detail/compat.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/verifier.hpp>

#include <reloco/allocator.hpp>
#include <reloco/array.hpp>
#include <reloco/bit_ops.hpp>
#include <reloco/error.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/span.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>

namespace microjit::codegen {

/** @brief The registers of a target that values may live in, one bit each. */
struct register_file {
  std::uint32_t lost = 0; ///< Those that a call may change.
  std::uint32_t kept = 0; ///< Those that a function has to restore before it returns.
  /// Those that arguments are passed in, in order. Some may not be for values to live in.
  reloco::span<const std::uint8_t> arguments{};
};

/** @brief The home of a value. */
struct location {
  enum class kind : std::uint8_t { none, reg, slot };
  kind where = kind::none; ///< `none` for constants, and what is absorbed.
  std::uint32_t index = 0; ///< Of the register or slot.
};

/** @brief The homes of the values of one verified function. */
class RELOCO_OWNER allocation {
public:
  explicit allocation(reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : alloc_(alloc), order_(alloc), values_(alloc), changed_(alloc), calls_(alloc), farthest_(alloc),
        expiring_(alloc), next_expiring_(alloc), free_(alloc) {}

  /** @brief Once. @p f must have passed `verify`. What is absorbed in @p chosen gets no home. */
  [[nodiscard]] MICROJIT_API reloco::result<void> try_compute(const ir::function &f, const selection &chosen,
                                                              register_file regs) noexcept;

  /** @brief All blocks, in the order to generate them: the entry first, slow blocks before exit blocks. */
  [[nodiscard]] reloco::span<const std::uint32_t> order() const noexcept RELOCO_LIFETIMEBOUND { return order_; }
  [[nodiscard]] location home(ir::value v) const noexcept { return values_[v.index].home; }
  [[nodiscard]] std::uint32_t slots() const noexcept { return slots_; }
  /** @brief Every register that is the home of something. */
  [[nodiscard]] std::uint32_t used() const noexcept { return used_; }
  /** @brief The registers in use that the block @p b may change, its calls included. */
  [[nodiscard]] std::uint32_t changed_by(std::uint32_t b) const noexcept { return changed_[b] & used_; }

private:
  static constexpr std::uint32_t none = ir::handle<void>::none;

  // Each block and each instruction has a number, in order. An instruction reads its operands at twice its number, and
  // writes its results one later.
  struct lifetime {
    std::uint32_t start = none;
    std::uint32_t end = 0;
    std::uint32_t last_block = 0; ///< Of the last use, as a place in `order_`.
    location home{};
    std::uint32_t partner = none;  ///< The block parameter it is passed to, or an argument for this parameter.
    std::uint32_t argument = none; ///< The register in which it arrives, or in which a call takes it.
  };
  struct active {
    std::uint32_t value = none;
    std::uint32_t end = 0;
  };
  struct free_slot {
    std::uint32_t slot = 0;
    std::uint32_t since = 0;
  };

  [[nodiscard]] MICROJIT_API reloco::result<void> try_put_in_order(const ir::function &f) noexcept;
  [[nodiscard]] MICROJIT_API reloco::result<void> try_measure(const ir::function &f, const selection &chosen,
                                                              register_file regs) noexcept;
  [[nodiscard]] MICROJIT_API reloco::result<void> try_widen(const ir::function &f) noexcept;
  MICROJIT_API void widen(std::uint32_t v, std::uint32_t home_block) noexcept;
  [[nodiscard]] MICROJIT_API reloco::result<void> try_assign(const ir::function &f, const selection &chosen,
                                                             register_file regs) noexcept;
  [[nodiscard]] MICROJIT_API reloco::result<void> try_place(std::uint32_t v, register_file regs,
                                                            std::uint32_t wanted) noexcept;
  [[nodiscard]] MICROJIT_API std::uint32_t wished(const lifetime &l, std::uint32_t free,
                                                  std::uint32_t wanted) const noexcept;
  MICROJIT_API void pair(const ir::function &f, const ir::instruction &in, std::uint32_t to, std::uint32_t at) noexcept;
  [[nodiscard]] MICROJIT_API reloco::result<void> try_give_slot(std::uint32_t v) noexcept;
  [[nodiscard]] MICROJIT_API reloco::result<void> try_release_slots(std::uint32_t number) noexcept;
  [[nodiscard]] MICROJIT_API bool crosses_call(const lifetime &l) const noexcept;
  [[nodiscard]] MICROJIT_API std::uint32_t farthest(std::uint32_t first, std::uint32_t last) const noexcept;
  MICROJIT_API void set_farthest(std::uint32_t at, std::uint32_t end) noexcept;
  MICROJIT_API void use(std::uint32_t v, std::uint32_t at, std::uint32_t block) noexcept;
  MICROJIT_API void define(std::uint32_t v, std::uint32_t at) noexcept;

  reloco::allocator_ref alloc_;
  reloco::vector<std::uint32_t> order_;
  reloco::vector<lifetime> values_;
  reloco::vector<std::uint32_t> changed_;       ///< By block.
  reloco::vector<std::uint32_t> calls_;         ///< When calls happen.
  reloco::vector<std::uint32_t> farthest_;      ///< A tree of maxima over `order_`: the ends of loops, by header.
  reloco::vector<std::uint32_t> expiring_;      ///< By number, the first value in a slot that ends there.
  reloco::vector<std::uint32_t> next_expiring_; ///< By value.
  reloco::vector<free_slot> free_;
  reloco::array<active, 32> active_{}; ///< By register.
  std::uint32_t normal_ = 0;           ///< Number of normal blocks, which are the first in `order_`.
  std::uint32_t rare_from_ = none;     ///< When the first slow or exit block starts.
  std::uint32_t slots_ = 0;
  std::uint32_t used_ = 0;
  bool rare_ = false; ///< The scan has come to the slow and exit blocks.
};

#if MICROJIT_SHARED_PROVIDE_DEFINITIONS
#include "allocation.ipp"
#endif

} // namespace microjit::codegen
