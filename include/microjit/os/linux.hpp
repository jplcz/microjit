// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/**
 * @file linux.hpp
 * @brief OS backend for Linux programs.
 *
 * No address is ever both writable and executable. Code memory is shared anonymous memory, mapped readable and
 * executable. Opening a part maps the same pages a second time (`mremap` with an old size of 0), readable and writable,
 * and closing unmaps that. So other code in the same pages can go on running meanwhile, there is no state besides the
 * page size, and no file descriptor.
 *
 * QEMU's user mode runs new code correctly, but does not notice when code that has run is overwritten through a second
 * mapping (seen with 11.0 for all targets but AArch64). Under it, put changed code into newly allocated memory.
 *
 * It uses the C library's wrappers of the system calls. A program includes this header itself: `microjit_compile.hpp`
 * leaves it out, as it does for every backend.
 */

#if !defined(__linux__)
#error "microjit/os/linux.hpp is only for Linux"
#endif

#include <microjit/os/backend.hpp>

#include <reloco/error.hpp>
#include <reloco/int_ops.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/value_ref.hpp>

#include <cerrno>
#include <cstddef>
#include <cstdint>

#include <linux/membarrier.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace microjit::os {

/** @brief Names the Linux backend. */
struct linux_backend_tag {};

template <> struct os_backend_traits<linux_backend_tag> {
  struct context_type {
    std::size_t page_size = 0;
  };

  /** @brief A context for this process. */
  [[nodiscard]] static reloco::result<context_type> try_create_context() noexcept {
    const long size = ::sysconf(_SC_PAGESIZE);
    if (size <= 0) {
      return reloco::unexpected(reloco::error::unsupported_operation);
    }
    context_type made;
    made.page_size = static_cast<std::size_t>(size);
    return made;
  }

  [[nodiscard]] static std::size_t page_size(reloco::value_ref<const context_type> ctx) noexcept {
    return ctx->page_size;
  }

  /** @brief At least @p size bytes, rounded up to whole pages. */
  [[nodiscard]] static reloco::result<code_range> try_allocate_code(reloco::value_ref<const context_type> ctx,
                                                                    std::size_t size) noexcept {
    const std::size_t mask = ctx->page_size - 1U;
    if (size == 0U) {
      return reloco::unexpected(reloco::error::invalid_argument);
    }
    const std::size_t whole = RELOCO_TRY(reloco::checked_add(size, mask)) & ~mask;
    RELOCO_UNSAFE("a new mapping, at an address that the kernel chooses") {
      void *const at = ::mmap(nullptr, whole, PROT_READ | PROT_EXEC, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
      if (at == MAP_FAILED) {
        return reloco::unexpected(failure());
      }
      return code_range{reinterpret_cast<std::uintptr_t>(at), whole};
    }
  }

  RELOCO_UNSAFE("callers pass a range try_allocate_code returned, which no CPU executes and nothing uses afterwards")
  static void release_code(reloco::value_ref<const context_type>, code_range range) noexcept {
    unmap(range.base, range.size);
  }

  RELOCO_UNSAFE("callers pass whole pages of code memory they own")
  [[nodiscard]] static reloco::result<std::uintptr_t> try_open_code(reloco::value_ref<const context_type>,
                                                                    code_range range) noexcept {
    RELOCO_UNSAFE("the pages belong to the caller, and the second mapping is at an address that the kernel chooses") {
      void *const view = ::mremap(reinterpret_cast<void *>(range.base), 0, range.size, MREMAP_MAYMOVE);
      if (view == MAP_FAILED) {
        return reloco::unexpected(failure());
      }
      const auto at = reinterpret_cast<std::uintptr_t>(view);
      if (::mprotect(view, range.size, PROT_READ | PROT_WRITE) != 0) {
        const reloco::error why = failure();
        unmap(at, range.size);
        return reloco::unexpected(why);
      }
      return at;
    }
  }

  RELOCO_UNSAFE("callers pass what try_open_code was given and has returned, and do not write there afterwards")
  static void close_code(reloco::value_ref<const context_type>, code_range range, std::uintptr_t view) noexcept {
    unmap(view, range.size);
  }

  /**
   * @brief Makes the caches agree, and then has every running thread of the process fetch its instructions again.
   *
   * The latter is `membarrier`, from Linux 4.16 on (`unsupported_operation` without it). On RISC-V, the call that
   * flushes the caches does both.
   */
  [[nodiscard]] static reloco::result<void> try_synchronize_code(reloco::value_ref<const context_type>,
                                                                 code_range range) noexcept {
    RELOCO_UNSAFE("only cache lines of the caller's code are touched") {
      char *const begin = reinterpret_cast<char *>(range.base);
      __builtin___clear_cache(begin, begin + range.size);
    }
#if !defined(__riscv)
    // Registering again does nothing, so nobody has to remember whether it was done.
    if (::syscall(SYS_membarrier, MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED_SYNC_CORE, 0, 0) != 0 ||
        ::syscall(SYS_membarrier, MEMBARRIER_CMD_PRIVATE_EXPEDITED_SYNC_CORE, 0, 0) != 0) {
      return reloco::unexpected(reloco::error::unsupported_operation);
    }
#endif
    return {};
  }

private:
  /** @brief What the last system call failed with. A security policy may forbid executable memory altogether. */
  [[nodiscard]] static reloco::error failure() noexcept {
    switch (errno) {
    case ENOMEM:
    case EAGAIN:
      return reloco::error::allocation_failed;
    case EINVAL:
      return reloco::error::invalid_argument;
    default:
      return reloco::error::unsupported_operation;
    }
  }

  static void unmap(std::uintptr_t at, std::size_t size) noexcept {
    RELOCO_UNSAFE("a whole mapping of this backend, which nothing uses any more") {
      // It only fails if the range is not one.
      static_cast<void>(::munmap(reinterpret_cast<void *>(at), size));
    }
  }
};

static_assert(is_os_backend_v<linux_backend_tag>);

} // namespace microjit::os
