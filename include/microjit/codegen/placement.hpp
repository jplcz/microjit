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
#include <reloco/optional.hpp>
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
    placed_code placed(ctx, code.entries.get_allocator());
    RELOCO_RETURN_IF_ERROR(placed.links_.try_append(reloco::span<const link_slot>(code.links)));
    RELOCO_RETURN_IF_ERROR(placed.targets_.try_resize(code.links.size(), std::uintptr_t{0}));
    for (const address_slot &slot : code.addresses) {
      if (placed.find_link(slot.to)) {
        continue;
      }
      if (slot.to.index >= externals.size() || externals[slot.to.index] == 0U) {
        return reloco::unexpected(reloco::error::invalid_argument);
      }
    }
    RELOCO_RETURN_IF_ERROR(placed.entries_.try_append(reloco::span<const std::uint32_t>(code.entries)));
    placed.is_thumb_ = code.cpu == arch::arch_id::thumb;
    placed.range_ = RELOCO_TRY(traits::try_allocate_code(placed.ctx(), code.bytes.size()));
    RELOCO_UNSAFE("the range is new, and nothing runs in it") {
      const std::uintptr_t view = RELOCO_TRY(traits::try_open_code(placed.ctx(), placed.range_));
      std::memcpy(reinterpret_cast<void *>(view), code.bytes.data(), code.bytes.size());
      for (const address_slot &slot : code.addresses) {
        const reloco::optional<std::size_t> link = placed.find_link(slot.to);
        const std::uintptr_t address =
            link ? reinterpret_cast<std::uintptr_t>(&placed.targets_[link.value()]) : externals[slot.to.index];
        std::memcpy(reinterpret_cast<void *>(view + slot.at), &address, sizeof address);
      }
      traits::close_code(placed.ctx(), placed.range_, view);
    }
    for (std::size_t i = 0; i < placed.links_.size(); ++i) {
      placed.targets_[i] = placed.address(placed.links_[i].resolver);
    }
    RELOCO_RETURN_IF_ERROR(traits::try_synchronize_code(placed.ctx(), placed.range_));
    return placed;
  }

  placed_code(placed_code &&other) noexcept
      : ctx_(other.ctx_), range_(std::exchange(other.range_, os::code_range{})), entries_(std::move(other.entries_)),
        links_(std::move(other.links_)), targets_(std::move(other.targets_)), is_thumb_(other.is_thumb_) {}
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

  /**
   * @brief From now on @p link leads to the function at @p to, which must be called like its resolver.
   *
   * The code may be running meanwhile, also on other CPUs. What has just read the link still goes to the function
   * before, so that must not be released until nothing can be on the way there. `invalid_argument` if @p link is no
   * link, or @p to is 0.
   */
  [[nodiscard]] reloco::result<void> try_set_link(ir::symbol link, std::uintptr_t to) noexcept {
    const reloco::optional<std::size_t> at = find_link(link);
    if (!at || to == 0U) {
      return reloco::unexpected(reloco::error::invalid_argument);
    }
    // Whoever reads the address also sees the code there.
    __atomic_store_n(&targets_[at.value()], to, __ATOMIC_RELEASE);
    return {};
  }
  /** @brief The link leads to its resolver again, as before a function is released that it led to. */
  [[nodiscard]] reloco::result<void> try_reset_link(ir::symbol link) noexcept {
    const reloco::optional<std::size_t> at = find_link(link);
    if (!at) {
      return reloco::unexpected(reloco::error::invalid_argument);
    }
    return try_set_link(link, address(links_[at.value()].resolver));
  }

  [[nodiscard]] os::code_range range() const noexcept { return range_; }

private:
  explicit placed_code(const context &ctx RELOCO_LIFETIMEBOUND,
                       reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : ctx_(ctx), entries_(alloc), links_(alloc), targets_(alloc) {}

  [[nodiscard]] reloco::optional<std::size_t> find_link(ir::symbol s) const noexcept {
    // They are in ascending order.
    std::size_t first = 0;
    std::size_t last = links_.size();
    while (first < last) {
      const std::size_t middle = first + (last - first) / 2U;
      if (links_[middle].link.index < s.index) {
        first = middle + 1U;
      } else {
        last = middle;
      }
    }
    return first < links_.size() && links_[first].link == s ? reloco::optional<std::size_t>(first) : reloco::nullopt;
  }

  [[nodiscard]] reloco::value_ref<const context> ctx() const noexcept { return ctx_; }

  reloco::value_ref<const context> ctx_;
  os::code_range range_{};
  reloco::vector<std::uint32_t> entries_;
  reloco::vector<link_slot> links_;
  reloco::vector<std::uintptr_t> targets_; ///< By link. The code has the addresses of these words.
  bool is_thumb_ = false;
};

} // namespace microjit::codegen
