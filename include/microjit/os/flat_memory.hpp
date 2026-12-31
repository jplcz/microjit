// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/**
 * @file flat_memory.hpp
 * @brief The backend for a system without an MMU, such as firmware: generated code goes into a range of RAM that the
 * caller sets aside, and that is always writable and executable.
 *
 * @code
 * using backend = microjit::os::flat_memory_tag<64, 512>; // 512 pages of 64 bytes
 * alignas(64) static unsigned char code_memory[64 * 512];
 * microjit::os::os_backend_traits<backend>::context_type context(address_of_code_memory, sizeof code_memory);
 * @endcode
 *
 * - It needs no system, allocator or lock. Every operation may be used from any thread, CPU or interrupt handler. It
 *   finds pages by taking them one at a time, so an allocation may fail while another one is just being tried in the
 *   same memory.
 * - Smaller pages waste less memory. They should not be smaller than the lines of the instruction cache, if there is
 * one.
 * - On Cortex-M, the default memory map lets code run at 0x00000000 to 0x3FFFFFFF and 0x60000000 to 0x9FFFFFFF. If the
 *   MPU is on, it has to allow execution, and writing by whoever generates code. Synchronizing uses registers that need
 *   privileged mode.
 * - On RISC-V without a system, synchronizing is a `fence.i`, so the CPU needs Zifencei.
 * - Synchronizing covers the CPU that does it. If others run the code too, each of them needs an `isb` (and, if it has
 *   an instruction cache of its own, to clear that), or on RISC-V a `fence.i`, before it does so for the first time.
 */

#include <microjit/os/backend.hpp>

#include <reloco/array.hpp>
#include <reloco/error.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/sync_atomic.hpp>
#include <reloco/value_ref.hpp>

#include <cstddef>
#include <cstdint>

namespace microjit::os {

/** @brief Names the backend for at most @p Pages pages of @p PageSize bytes, a power of 2 from 8 on. */
template <std::size_t PageSize = 64, std::size_t Pages = 1024> struct flat_memory_tag {
  static_assert(PageSize >= 8U && (PageSize & (PageSize - 1U)) == 0U, "the size of a page is a power of 2 from 8 on");
  static_assert(Pages > 0U && Pages <= SIZE_MAX / PageSize, "that many pages do not fit any memory");
};

namespace detail {

#if defined(__ARM_ARCH_PROFILE) && __ARM_ARCH_PROFILE == 'M'
/** @brief Writes the address of each line with a part of the range to @p to. Lines have 4 << @p size_code bytes. */
inline void each_line(std::uintptr_t start, std::size_t size, unsigned size_code, volatile std::uint32_t &to) noexcept {
  const unsigned bits = size_code + 2U;
  const std::uintptr_t first = start >> bits;
  const std::uintptr_t count = size == 0U ? 0U : ((start + (size - 1U)) >> bits) - first + 1U;
  for (std::uintptr_t i = 0; i < count; ++i) {
    to = static_cast<std::uint32_t>((first + i) << bits);
  }
}
/** @brief Writes back what was written at @p view, and drops old instructions at @p range. For Armv7-M and later. */
inline void synchronize_flat_memory(code_range range, std::uintptr_t view) noexcept {
  RELOCO_UNSAFE("registers that every Armv7-M and Armv8-M Mainline CPU has; these only affect caches and pipelines") {
    const auto at = [](std::uintptr_t a) { return reinterpret_cast<volatile std::uint32_t *>(a); };
    __asm__ volatile("dsb" ::: "memory");
    // CLIDR says up to which level caches have to agree. Without caches it is 0, as is CTR on some CPUs.
    if ((*at(0xE000ED78U) >> 27U & 7U) != 0U) {
      const std::uint32_t type = *at(0xE000ED7CU);                      // CTR
      each_line(view, range.size, type >> 16U & 15U, *at(0xE000EF64U)); // DCCMVAU
      __asm__ volatile("dsb" ::: "memory");
      each_line(range.base, range.size, type & 15U, *at(0xE000EF58U)); // ICIMVAU
      *at(0xE000EF78U) = 0;                                            // BPIALL
      __asm__ volatile("dsb" ::: "memory");
    }
    __asm__ volatile("isb" ::: "memory");
  }
}
#elif defined(__riscv) && !defined(__linux__)
/** @brief Lets this CPU see what it has written. Other CPUs that run the code need a `fence.i` of their own. */
inline void synchronize_flat_memory(code_range, std::uintptr_t) noexcept {
  RELOCO_UNSAFE("only affects caches and pipelines") {
    __asm__ volatile("fence rw, rw\n .4byte 0x0000100F" ::: "memory"); // fence.i, which assemblers may not know
  }
}
#else
inline void synchronize_flat_memory(code_range range, std::uintptr_t view) noexcept {
  RELOCO_UNSAFE("only cache lines of the caller's code are touched") {
    char *const written = reinterpret_cast<char *>(view);
    __builtin___clear_cache(written, written + range.size);
    if (view != range.base) {
      char *const begin = reinterpret_cast<char *>(range.base);
      __builtin___clear_cache(begin, begin + range.size);
    }
  }
}
#endif

} // namespace detail

template <std::size_t PageSize, std::size_t Pages> struct os_backend_traits<flat_memory_tag<PageSize, Pages>> {
  /** @brief The memory, and which of its pages are taken. Has to stay where it is while there is code in it. */
  class context_type {
  public:
    /**
     * @brief All whole pages in @p size bytes at @p base, as far as there are @p Pages of them.
     *
     * @p written_at is where the same memory is written, if that is another address, as on chips whose RAM is on two
     * buses.
     */
    context_type(std::uintptr_t base, std::size_t size, std::uintptr_t written_at) noexcept {
      const std::size_t skipped = static_cast<std::size_t>(0U - base) & (PageSize - 1U);
      if (size > skipped) {
        const std::size_t whole = (size - skipped) / PageSize;
        base_ = base + skipped;
        distance_ = written_at - base;
        pages_ = whole < Pages ? whole : Pages;
      }
    }
    context_type(std::uintptr_t base, std::size_t size) noexcept : context_type(base, size, base) {}

    /** @brief Bytes in all pages, taken or not. */
    [[nodiscard]] std::size_t capacity() const noexcept { return pages_ * PageSize; }
    /** @brief Bytes in the pages that are not taken, which may not be next to each other. */
    [[nodiscard]] std::size_t available() const noexcept {
      std::size_t free = 0;
      for (std::size_t i = 0; i < pages_; ++i) {
        const std::uint32_t word = taken_[i / 32U].load(std::memory_order_relaxed);
        free += (word >> i % 32U & 1U) == 0U ? PageSize : 0U;
      }
      return free;
    }

  private:
    friend struct os_backend_traits;

    [[nodiscard]] bool take(std::size_t page) const noexcept {
      const std::uint32_t bit = std::uint32_t{1} << page % 32U;
      return (taken_[page / 32U].fetch_or(bit, std::memory_order_acquire) & bit) == 0U;
    }
    void give_back(std::size_t first, std::size_t count) const noexcept {
      for (std::size_t i = 0; i < count; ++i) {
        const std::size_t page = first + i;
        taken_[page / 32U].fetch_and(~(std::uint32_t{1} << page % 32U), std::memory_order_release);
      }
    }

    std::uintptr_t base_ = 0;
    std::uintptr_t distance_ = 0; ///< From where code runs to where it is written.
    std::size_t pages_ = 0;
    RELOCO_UNSAFE("the elements are atomic, and the array itself never changes")
    mutable reloco::array<reloco::sync_atomic<std::uint32_t>, (Pages - 1U) / 32U + 1U> taken_{};
  };

  [[nodiscard]] static std::size_t page_size(reloco::value_ref<const context_type>) noexcept { return PageSize; }

  /** @brief The first pages that are free and next to each other. */
  [[nodiscard]] static reloco::result<code_range> try_allocate_code(reloco::value_ref<const context_type> ctx,
                                                                    std::size_t size) noexcept {
    if (size == 0U) {
      return reloco::unexpected(reloco::error::invalid_argument);
    }
    const std::size_t count = (size - 1U) / PageSize + 1U;
    std::size_t first = 0;
    std::size_t have = 0;
    while (count <= ctx->pages_ && first <= ctx->pages_ - count) {
      if (ctx->take(first + have)) {
        ++have;
        if (have == count) {
          return code_range{ctx->base_ + first * PageSize, count * PageSize};
        }
        continue;
      }
      ctx->give_back(first, have);
      first += have + 1U;
      have = 0;
    }
    return reloco::unexpected(reloco::error::allocation_failed);
  }

  RELOCO_UNSAFE("callers pass a range try_allocate_code returned, which no CPU executes and nothing uses afterwards")
  static void release_code(reloco::value_ref<const context_type> ctx, code_range range) noexcept {
    ctx->give_back((range.base - ctx->base_) / PageSize, range.size / PageSize);
  }

  RELOCO_UNSAFE("callers pass whole pages of code memory they own, which no CPU executes until they are closed")
  [[nodiscard]] static reloco::result<std::uintptr_t> try_open_code(reloco::value_ref<const context_type> ctx,
                                                                    code_range range) noexcept {
    return range.base + ctx->distance_;
  }

  RELOCO_UNSAFE("callers pass what try_open_code was given and has returned, and do not write there afterwards")
  static void close_code(reloco::value_ref<const context_type>, code_range, std::uintptr_t) noexcept {}

  [[nodiscard]] static reloco::result<void> try_synchronize_code(reloco::value_ref<const context_type> ctx,
                                                                 code_range range) noexcept {
    detail::synchronize_flat_memory(range, range.base + ctx->distance_);
    return {};
  }
};

static_assert(is_os_backend_v<flat_memory_tag<>>);

} // namespace microjit::os
