// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file placement.hpp
 * @brief Puts generated code into executable memory, through an OS backend (`microjit/os/backend.hpp`).
 *
 * @code
 * using backend = microjit::os::linux_backend_tag;
 * auto context = microjit::os::os_backend_traits<backend>::try_create_context();
 * auto placed = placed_code<backend>::try_place(context.value(), code, externals);
 * RELOCO_UNSAFE("the function takes and returns an int, and `placed` is alive") {
 *   reinterpret_cast<int (*)(int)>(placed.value().address(symbol))(1);
 * }
 * @endcode
 */

#include <microjit/codegen/machine_code.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/os/backend.hpp>

#include <reloco/error.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/span.hpp>
#include <reloco/value_ref.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>

namespace microjit::codegen {

/** @brief Code that can run, until this object is destroyed. Nothing may be running in it then. */
template <class Backend> class RELOCO_OWNER placed_code {
  static_assert(os::is_os_backend_v<Backend>, "placed_code needs a complete OS backend");
  using traits = os::os_backend_traits<Backend>;

public:
  using context = typename traits::context_type;

  /**
   * @brief Places @p code. @p externals has the address of each external, by symbol; the other entries do not matter.
   *
   * `invalid_argument` if an external that is called has no address, or 0.
   */
  [[nodiscard]] static reloco::result<placed_code> try_place(const context &ctx RELOCO_LIFETIMEBOUND,
                                                             const machine_code &code,
                                                             reloco::span<const std::uintptr_t> externals) noexcept {
    for (const address_slot &slot : code.addresses) {
      if (slot.to.index >= externals.size() || externals[slot.to.index] == 0U) {
        return reloco::unexpected(reloco::error::invalid_argument);
      }
    }
    placed_code placed(ctx, code.entries.get_allocator());
    RELOCO_RETURN_IF_ERROR(placed.entries_.try_append(reloco::span<const std::uint32_t>(code.entries)));
    placed.is_thumb_ = code.cpu == arch::arch_id::thumb;
    placed.range_ = RELOCO_TRY(traits::try_allocate_code(placed.ctx(), code.bytes.size()));
    RELOCO_UNSAFE("the range is new, and nothing runs in it") {
      const std::uintptr_t view = RELOCO_TRY(traits::try_open_code(placed.ctx(), placed.range_));
      std::memcpy(reinterpret_cast<void *>(view), code.bytes.data(), code.bytes.size());
      for (const address_slot &slot : code.addresses) {
        const std::uintptr_t address = externals[slot.to.index];
        std::memcpy(reinterpret_cast<void *>(view + slot.at), &address, sizeof address);
      }
      traits::close_code(placed.ctx(), placed.range_, view);
    }
    RELOCO_RETURN_IF_ERROR(traits::try_synchronize_code(placed.ctx(), placed.range_));
    return placed;
  }

  placed_code(placed_code &&other) noexcept
      : ctx_(other.ctx_), range_(std::exchange(other.range_, os::code_range{})), entries_(std::move(other.entries_)),
        is_thumb_(other.is_thumb_) {}
  placed_code(const placed_code &) = delete;
  placed_code &operator=(const placed_code &) = delete;
  placed_code &operator=(placed_code &&) = delete;
  ~placed_code() {
    if (range_.size != 0U) {
      RELOCO_UNSAFE("the owner says that nothing runs in it") { traits::release_code(ctx(), range_); }
    }
  }

  /** @brief The address to call the function @p s at, which must not be an external. For Thumb, its lowest bit is 1. */
  [[nodiscard]] std::uintptr_t address(ir::symbol s) const noexcept {
    return range_.base + entries_[s.index] + (is_thumb_ ? 1U : 0U);
  }
  [[nodiscard]] os::code_range range() const noexcept { return range_; }

private:
  explicit placed_code(const context &ctx RELOCO_LIFETIMEBOUND,
                       reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : ctx_(ctx), entries_(alloc) {}

  [[nodiscard]] reloco::value_ref<const context> ctx() const noexcept { return ctx_; }

  reloco::value_ref<const context> ctx_;
  os::code_range range_{};
  reloco::vector<std::uint32_t> entries_;
  bool is_thumb_ = false;
};

} // namespace microjit::codegen
