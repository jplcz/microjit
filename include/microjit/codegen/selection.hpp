// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file selection.hpp
 * @brief Which operations are done as a part of the instruction that uses them, for any target.
 *
 * One machine instruction often does what several operations of the IR say: a load adds up its address, a branch
 * compares. An operation is *absorbed* if everything that uses it can do it as well. No code is generated for it, its
 * result has no register, and its operands are read where the result is used.
 *
 * A target says what its instructions can do in `selection_rules`. The code generator then has to do it: whenever an
 * operand is absorbed, it generates the longer form.
 *
 * There is no rule for arithmetic with an operand in memory. It saves a few bytes, but a loop that adds to a cell of
 * memory each time around was up to 60% slower with it than with a separate load.
 */

#include <microjit/detail/compat.hpp>
#include <microjit/ir/module.hpp>

#include <reloco/allocator.hpp>
#include <reloco/array.hpp>
#include <reloco/error.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/optional.hpp>
#include <reloco/span.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>

namespace microjit::codegen {

/** @brief What the instructions of a target can do. */
struct selection_rules {
  bool free_zext = false;       ///< Values are held extended with zeros, so `zext` does nothing.
  bool indexed_access = false;  ///< A load or store adds an index of the size of a pointer to its address.
  std::uint8_t most_shift = 0;  ///< Such an index can be shifted left so far.
  bool compare_and_use = false; ///< Whatever has a condition can compare for it.
  bool compare_memory = false;  ///< `icmp` can have an operand in memory.
  bool indexed_offset = false;  ///< An access with an index can also have an offset.
  std::uint8_t most_sum_shift =
      0;                      ///< The same as `most_shift` for an operand of `add`, or an index that is only added.
  bool keep_in_flags = false; ///< See `in_flags`.
  unsigned pointer_bits = 64;
};

/** @brief The operand of @p in that is a condition; empty if it has none. */
[[nodiscard]] MICROJIT_API reloco::optional<std::size_t> condition_operand(const ir::instruction &in) noexcept;

/** @brief The absorbed operations of one verified function. */
class RELOCO_OWNER selection {
public:
  explicit selection(reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : absorbed_(alloc), uses_(alloc), claims_(alloc), user_(alloc), writes_before_(alloc), list_(alloc),
        in_flags_(alloc) {}

  /** @brief Once. */
  [[nodiscard]] MICROJIT_API reloco::result<void> try_compute(const ir::function &f,
                                                              const selection_rules &rules) noexcept;

  /** @brief No code is generated for the instruction @p i itself. */
  [[nodiscard]] bool is_absorbed(std::uint32_t i) const noexcept { return absorbed_[i]; }
  /** @brief How often @p v is an operand. */
  [[nodiscard]] std::uint32_t uses(std::uint32_t v) const noexcept { return uses_[v]; }
  /**
   * @brief The second result of an operation, @p v, stays in the CPU's flags and has no register.
   *
   * Either only the next instruction uses it, as the carry of a longer sum or difference. Or it is only a condition, of
   * `select`s that follow without a gap, and of what comes after them. Until its last use, nothing may change the
   * flags.
   */
  [[nodiscard]] bool in_flags(std::uint32_t v) const noexcept { return in_flags_[v]; }
  /** @brief The instruction that gives @p v, if it is absorbed. */
  [[nodiscard]] reloco::optional<ir::instruction> absorbed(const ir::function &f, std::uint32_t v) const noexcept {
    const ir::value_info info = f.values()[v];
    if (info.kind != ir::value_kind::result || !absorbed_[info.definition]) {
      return reloco::nullopt;
    }
    return f.instructions()[info.definition];
  }

  /** @brief Calls @p on_value with each value that is read where @p in is, from its home: operands, and those of
   * absorbed ones. */
  template <class OnValue>
  void visit_read(const ir::function &f, const ir::instruction &in, OnValue &&on_value) const noexcept {
    ir::visit_operands(
        f, in,
        [&](ir::value first) {
          // Absorbed operations are nested a few levels deep, by the rules.
          reloco::array<std::uint32_t, 16> left{};
          std::size_t count = 1;
          left[0] = first.index;
          while (count > 0U) {
            const std::uint32_t v = left[--count];
            const reloco::optional<ir::instruction> inner = absorbed(f, v);
            if (!inner) {
              if (!in_flags_[v]) {
                on_value(ir::value{v});
              }
              continue;
            }
            ir::visit_operands(
                f, inner.value(), [&](ir::value each) { left[count++] = each.index; }, [](ir::block, std::uint32_t) {});
          }
        },
        [](ir::block, std::uint32_t) {});
  }

private:
  static constexpr std::uint32_t none = ir::handle<void>::none;

  [[nodiscard]] MICROJIT_API reloco::result<void> try_count(const ir::function &f) noexcept;
  MICROJIT_API void decide(const ir::function &f, const selection_rules &rules, std::uint32_t i) noexcept;
  MICROJIT_API void claim(const ir::function &f, std::uint32_t v, std::uint32_t user) noexcept;
  [[nodiscard]] MICROJIT_API reloco::optional<ir::instruction>
  made_near(const ir::function &f, std::uint32_t v, std::uint32_t user, ir::opcode op) const noexcept;
  MICROJIT_API void claim_address(const ir::function &f, const selection_rules &rules, std::uint32_t i) noexcept;
  [[nodiscard]] MICROJIT_API bool claim_shifted(const ir::function &f, const selection_rules &rules, std::uint32_t i,
                                                std::size_t k) noexcept;
  [[nodiscard]] MICROJIT_API bool claim_load(const ir::function &f, std::uint32_t i, std::size_t k) noexcept;
  MICROJIT_API void claim_operands(const ir::function &f, const selection_rules &rules, std::uint32_t i) noexcept;
  MICROJIT_API void claim_condition(const ir::function &f, const selection_rules &rules, std::uint32_t v,
                                    std::uint32_t user) noexcept;
  [[nodiscard]] MICROJIT_API bool is_opposite(const ir::function &f, const ir::instruction &in) const noexcept;
  [[nodiscard]] MICROJIT_API std::uint32_t next_done(const ir::function &f, std::uint32_t i) const noexcept;
  [[nodiscard]] MICROJIT_API bool stays_in_flags(const ir::function &f, std::uint32_t i) const noexcept;
  [[nodiscard]] MICROJIT_API std::uint32_t done_at(std::uint32_t i) const noexcept;

  reloco::vector<bool> absorbed_;               ///< By instruction.
  reloco::vector<std::uint32_t> uses_;          ///< By value.
  reloco::vector<std::uint32_t> claims_;        ///< By value: how many of the uses could absorb it.
  reloco::vector<std::uint32_t> user_;          ///< By instruction: the one that absorbs it, if there is only one.
  reloco::vector<std::uint32_t> writes_before_; ///< By instruction: how often memory may have changed in its block.
  reloco::vector<std::uint32_t> list_;
  reloco::vector<bool> in_flags_; ///< By value.
};

#if MICROJIT_SHARED_PROVIDE_DEFINITIONS
#include "selection.ipp"
#endif

} // namespace microjit::codegen
