// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/**
 * @file backend_archetype.hpp
 * @brief Declarations-only archetype of a complete OS backend.
 *
 * Copy it as the starting point for a new port: rename the tag, fill in `context_type` and define the operations.
 * Nothing here is defined, so the archetype can be checked against the contract but never called.
 */

#include <microjit/os/backend.hpp>

#include <reloco/error.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/value_ref.hpp>

#include <cstddef>
#include <cstdint>

namespace microjit::os {

/** @brief Names the archetype backend. */
struct archetype_backend_tag {};

template <> struct os_backend_traits<archetype_backend_tag> {
  /// Backend state, owned by the caller and shared by every thread; what changes in it is atomic or locked.
  struct context_type {
    std::size_t page_size = 0;
  };

  [[nodiscard]] static std::size_t page_size(reloco::value_ref<const context_type> ctx) noexcept;
  [[nodiscard]] static reloco::result<code_range> try_allocate_code(reloco::value_ref<const context_type> ctx,
                                                                    std::size_t size) noexcept;
  RELOCO_UNSAFE("callers pass a range try_allocate_code returned, which no CPU executes and nothing uses afterwards")
  static void release_code(reloco::value_ref<const context_type> ctx, code_range range) noexcept;
  RELOCO_UNSAFE("callers pass whole pages of code memory they own, which no CPU executes until they are closed")
  [[nodiscard]] static reloco::result<std::uintptr_t> try_open_code(reloco::value_ref<const context_type> ctx,
                                                                    code_range range) noexcept;
  RELOCO_UNSAFE("callers pass what try_open_code was given and has returned, and do not write there afterwards")
  static void close_code(reloco::value_ref<const context_type> ctx, code_range range, std::uintptr_t view) noexcept;
  [[nodiscard]] static reloco::result<void> try_synchronize_code(reloco::value_ref<const context_type> ctx,
                                                                 code_range range) noexcept;
};

static_assert(is_os_backend_v<archetype_backend_tag>);

} // namespace microjit::os
