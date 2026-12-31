// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file interpreter.hpp
 * @brief The reference interpreter: runs verified IR without generating code (docs/ir-design.md, section 12).
 *
 * It says what a function means, and code generators are tested against it. It also runs where memory cannot be made
 * executable. A program accesses real memory: a `ptr` is an address of this process, and a wrong one does what the
 * machine does.
 *
 * @code
 * ir::interpreter run(module, engine, alloc);           // `engine` performs the calls of externals
 * reloco::array<std::uint64_t, 1> results{};
 * auto end = run.try_call(module.find("f").value(), arguments, results, 1000000);
 * // end.value() is outcome::returned, outcome::trapped or outcome::out_of_steps
 * @endcode
 */

#include <microjit/detail/compat.hpp>
#include <microjit/ir/eval.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/type.hpp>

#include <reloco/allocator.hpp>
#include <reloco/array.hpp>
#include <reloco/error.hpp>
#include <reloco/function_ref.hpp>
#include <reloco/int_ops.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/optional.hpp>
#include <reloco/span.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace microjit::ir {

/** @brief How a run ended. */
enum class outcome : std::uint8_t {
  returned,
  trapped,      ///< It came to a `trap`.
  out_of_steps, ///< It was stopped, and cannot be continued.
};

/**
 * @brief Performs a call of an external: the arguments, and where to put the results. Values are as in `eval.hpp`:
 * the low bits of 64, for floats their bits.
 */
using external_handler = reloco::function_ref<void(symbol callee, reloco::span<const std::uint64_t> arguments,
                                                   reloco::span<std::uint64_t> results)>;

/** @brief Runs the functions of one module, all of which must have passed `verify`. Calls do not recurse. */
class RELOCO_OWNER interpreter {
public:
  interpreter(const module &m RELOCO_LIFETIMEBOUND, external_handler externals RELOCO_LIFETIMEBOUND,
              reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : m_(m), externals_(externals), frames_(alloc), values_(alloc), moved_(alloc), given_(alloc) {}

  /**
   * @brief Says where the functions are, by symbol, for indirect calls, and for links which
   * function they lead to. The numbers only have to differ; 0 is none, and leaves a link with its resolver.
   *
   * @p addresses must stay until the last run.
   */
  void set_addresses(reloco::span<const std::uint64_t> addresses RELOCO_LIFETIME_CAPTURE_BY_THIS) noexcept {
    addresses_ = addresses;
  }

  /**
   * @brief Calls the function @p callee. At most @p steps instructions are run, those of its callees included.
   *
   * `invalid_argument` if @p callee is no function with a body or the numbers of arguments or results do not match,
   * or if an indirect call finds no function that is called in this way at its address, or an atomic access is not
   * aligned. `unsupported_operation` if this machine has no atomic access of that size.
   * `allocation_failed` if memory runs out, in the middle of the run.
   */
  [[nodiscard]] MICROJIT_API reloco::result<outcome> try_call(symbol callee,
                                                              reloco::span<const std::uint64_t> arguments,
                                                              reloco::span<std::uint64_t> results,
                                                              std::uint64_t steps) noexcept;

private:
  /** @brief A piece of the stack slots, with their greatest alignment. */
  struct alignas(most_slot_alignment) slot_bytes {
    reloco::array<std::uint8_t, most_slot_alignment> bytes{};
  };
  struct RELOCO_OWNER frame {
    explicit frame(reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept : slots(alloc) {}
    std::uint32_t body = 0;                    ///< The function.
    std::uint32_t at = 0;                      ///< The instruction that is run next or, in a caller, waits.
    std::uint32_t detour = handle<void>::none; ///< The instruction that entered the slow block.
    std::size_t base = 0;                      ///< Where its values start.
    std::size_t used = 0;                      ///< How much of `slots` has been given out.
    reloco::vector<slot_bytes> slots;
  };

  [[nodiscard]] frame &top() noexcept RELOCO_LIFETIMEBOUND { return frames_[frames_.size() - 1U]; }
  [[nodiscard]] const frame &top() const noexcept RELOCO_LIFETIMEBOUND { return frames_[frames_.size() - 1U]; }
  [[nodiscard]] const function &running() const noexcept RELOCO_LIFETIMEBOUND { return m_.functions()[top().body]; }

  [[nodiscard]] MICROJIT_API std::uint64_t get(std::uint32_t v) const noexcept;
  [[nodiscard]] std::uint32_t word(const instruction &in, std::size_t i) const noexcept {
    return running().operands(in)[i];
  }
  void set(std::uint32_t v, std::uint64_t n) noexcept { values_[top().base + v] = n; }

  [[nodiscard]] MICROJIT_API reloco::result<void> try_enter(std::uint32_t body) noexcept;
  [[nodiscard]] MICROJIT_API reloco::result<void> try_collect(const instruction &in, std::size_t first,
                                                              std::size_t count) noexcept;
  MICROJIT_API void spread(std::uint32_t first) noexcept;
  [[nodiscard]] MICROJIT_API reloco::result<void> try_go_to(const instruction &in, std::size_t at) noexcept;
  [[nodiscard]] MICROJIT_API reloco::result<void> try_access(const instruction &in) noexcept;
  [[nodiscard]] MICROJIT_API reloco::result<void> try_atomic(const instruction &in, std::uintptr_t at) noexcept;
  [[nodiscard]] MICROJIT_API reloco::result<void> try_call_from(const instruction &in) noexcept;
  [[nodiscard]] MICROJIT_API reloco::optional<symbol> function_at(std::uint64_t address, symbol like) const noexcept;
  [[nodiscard]] MICROJIT_API reloco::result<void> try_add_slot(const instruction &in) noexcept;
  MICROJIT_API void compute(const instruction &in) noexcept;
  [[nodiscard]] MICROJIT_API reloco::result<void> try_step(const instruction &in) noexcept;

  const module &m_;
  external_handler externals_;
  reloco::span<const std::uint64_t> addresses_;
  reloco::vector<frame> frames_;
  reloco::vector<std::uint64_t> values_; ///< Of all frames.
  reloco::vector<std::uint64_t> moved_;  ///< Arguments and results on their way: they are all read before any is set.
  reloco::vector<std::uint64_t> given_;  ///< Results of an external.
};

#if MICROJIT_SHARED_PROVIDE_DEFINITIONS
#include "interpreter.ipp"
#endif

} // namespace microjit::ir
