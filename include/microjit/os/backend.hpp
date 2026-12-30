// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/**
 * @file backend.hpp
 * @brief The contract between microjit and the system it runs on: where generated code lives.
 *
 * Everything else (IR, optimization, instruction encoding) is plain computation on memory from a
 * `reloco::allocator_ref`. Only executable memory needs the system, so only that goes through
 * `os_backend_traits<Tag>`. microjit never makes a system call, changes a page table or maintains a cache itself.
 *
 * It is reloco's provider pattern (reloco `docs/extending.md`), as in microlinker: an empty tag names the backend, and
 * `os_backend_traits<Tag>` declares `context_type`, held by the caller, and static operations that take it shared
 * (`value_ref<const context_type>`, Rust's `&self`), from any thread.
 *
 * | Operation | Purpose |
 * |---|---|
 * | `page_size(ctx) -> std::size_t` | Granularity of the ranges below |
 * | `try_allocate_code(ctx, size) -> result<code_range>` | Memory that can be executed, whole pages |
 * | `release_code(ctx, range) -> void` | Give it back |
 * | `try_open_code(ctx, range) -> result<std::uintptr_t>` | Make pages of it writable; the address to write them at |
 * | `close_code(ctx, range, view) -> void` | End the writing: the pages are executable and no longer writable there |
 * | `try_synchronize_code(ctx, range) -> result<void>` | Make every CPU see the new instructions (caches, pipelines) |
 *
 * The order is always open, write through the view, close, synchronize, run. The view is a separate address so that one
 * contract covers the ways systems keep memory from being writable and executable at once:
 *
 * - two mappings of the same pages: the view is the other mapping, and open and close do little;
 * - changing the protection: the view is `range.base` itself, writable from open to close;
 * - a microcontroller without an MMU: the view is `range.base` (or the RAM's data-bus alias), and open and close do
 *   nothing.
 *
 * While a range is open, no CPU executes it: the backend may have taken away its execute permission. Changing code that
 * may be running (linking fragments to one another) will be an optional operation, found at compile time like
 * microlinker's; until then only fresh code is written.
 *
 * `<microjit/os/backend_archetype.hpp>` is a template for a new port.
 */

#include <microjit/detail/compat.hpp>

#include <reloco/error.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/send_sync.hpp>
#include <reloco/value_ref.hpp>

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

namespace microjit::os {

/** @brief A range of code memory, at the addresses it is executed at. */
struct code_range {
  std::uintptr_t base = 0;
  std::size_t size = 0;
};

/** @brief Primary template, intentionally undefined: each backend specializes it. */
template <typename Tag> struct os_backend_traits;

namespace detail {

template <typename Tag, typename = void> struct is_os_backend : std::false_type {};

template <typename Tag> struct is_os_backend<Tag, std::void_t<typename os_backend_traits<Tag>::context_type>> {
  using traits = os_backend_traits<Tag>;
  using ctx = reloco::value_ref<const typename traits::context_type>;

  // Each operation exists, is noexcept and returns exactly what the table above says.
  template <typename T>
  static constexpr auto has_page_size(int) -> decltype(T::page_size(std::declval<ctx>()), bool{}) {
    return noexcept(T::page_size(std::declval<ctx>())) &&
           std::is_same_v<decltype(T::page_size(std::declval<ctx>())), std::size_t>;
  }
  template <typename T> static constexpr bool has_page_size(long) { return false; }

  template <typename T>
  static constexpr auto has_allocate(int)
      -> decltype(T::try_allocate_code(std::declval<ctx>(), std::size_t{}), bool{}) {
    return noexcept(T::try_allocate_code(std::declval<ctx>(), std::size_t{})) &&
           std::is_same_v<decltype(T::try_allocate_code(std::declval<ctx>(), std::size_t{})),
                          reloco::result<code_range>>;
  }
  template <typename T> static constexpr bool has_allocate(long) { return false; }

  template <typename T>
  static constexpr auto has_release(int) -> decltype(T::release_code(std::declval<ctx>(), code_range{}), bool{}) {
    return noexcept(T::release_code(std::declval<ctx>(), code_range{})) &&
           std::is_same_v<decltype(T::release_code(std::declval<ctx>(), code_range{})), void>;
  }
  template <typename T> static constexpr bool has_release(long) { return false; }

  template <typename T>
  static constexpr auto has_open(int) -> decltype(T::try_open_code(std::declval<ctx>(), code_range{}), bool{}) {
    return noexcept(T::try_open_code(std::declval<ctx>(), code_range{})) &&
           std::is_same_v<decltype(T::try_open_code(std::declval<ctx>(), code_range{})),
                          reloco::result<std::uintptr_t>>;
  }
  template <typename T> static constexpr bool has_open(long) { return false; }

  template <typename T>
  static constexpr auto has_close(int)
      -> decltype(T::close_code(std::declval<ctx>(), code_range{}, std::uintptr_t{}), bool{}) {
    return noexcept(T::close_code(std::declval<ctx>(), code_range{}, std::uintptr_t{})) &&
           std::is_same_v<decltype(T::close_code(std::declval<ctx>(), code_range{}, std::uintptr_t{})), void>;
  }
  template <typename T> static constexpr bool has_close(long) { return false; }

  template <typename T>
  static constexpr auto has_synchronize(int)
      -> decltype(T::try_synchronize_code(std::declval<ctx>(), code_range{}), bool{}) {
    return noexcept(T::try_synchronize_code(std::declval<ctx>(), code_range{})) &&
           std::is_same_v<decltype(T::try_synchronize_code(std::declval<ctx>(), code_range{})), reloco::result<void>>;
  }
  template <typename T> static constexpr bool has_synchronize(long) { return false; }

  static constexpr bool value = reloco::is_sync_v<typename traits::context_type> && has_page_size<traits>(0) &&
                                has_allocate<traits>(0) && has_release<traits>(0) && has_open<traits>(0) &&
                                has_close<traits>(0) && has_synchronize<traits>(0);
};

} // namespace detail

/** @brief `Tag` names a complete backend. Assert it next to a port: `static_assert(is_os_backend_v<my_tag>)`. */
template <typename Tag> inline constexpr bool is_os_backend_v = detail::is_os_backend<Tag>::value;

} // namespace microjit::os
