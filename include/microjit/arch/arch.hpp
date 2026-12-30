// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/**
 * @file arch.hpp
 * @brief The architectures code can be generated for, and the one this program runs on.
 *
 * The target is a run-time value, not the host: a code generator can be built and tested on any machine, and code can
 * be made ahead of time for another one. Only running the result needs `target == host_arch()`.
 */

#include <microjit/detail/compat.hpp>

#include <reloco/lifetime.hpp>
#include <reloco/optional.hpp>
#include <reloco/string_view.hpp>

#include <cstdint>

namespace microjit::arch {

/** @brief A target architecture. Naming one here does not mean that a code generator for it exists yet. */
enum class arch_id : std::uint8_t {
  x86,
  x86_64,
  arm,   ///< A32: Armv7-A.
  thumb, ///< T32: Cortex-M from Armv7-M on, which has no A32.
  aarch64,
  riscv32,
  riscv64,
};

/** @brief Bytes in an address of @p arch: the size of the IR's `ptr`. */
[[nodiscard]] constexpr unsigned pointer_size(arch_id arch) noexcept {
  return arch == arch_id::x86_64 || arch == arch_id::aarch64 || arch == arch_id::riscv64 ? 8U : 4U;
}

/** @brief The architecture this code was compiled for; empty if it is none of `arch_id`. */
[[nodiscard]] constexpr reloco::optional<arch_id> host_arch() noexcept {
#if defined(__x86_64__)
  return arch_id::x86_64;
#elif defined(__i386__)
  return arch_id::x86;
#elif defined(__aarch64__)
  return arch_id::aarch64;
#elif defined(__arm__) && __ARM_ARCH_PROFILE == 'M'
  return arch_id::thumb;
#elif defined(__arm__)
  return arch_id::arm;
#elif defined(__riscv) && __riscv_xlen == 64
  return arch_id::riscv64;
#elif defined(__riscv) && __riscv_xlen == 32
  return arch_id::riscv32;
#else
  return reloco::nullopt;
#endif
}

/** @brief The name of @p arch (`"x86_64"`, `"riscv32"`, ...), for logs and the textual IR. */
[[nodiscard]] MICROJIT_API reloco::string_view arch_name(arch_id arch) noexcept;

#if MICROJIT_SHARED_PROVIDE_DEFINITIONS
#include "arch.ipp"
#endif

} // namespace microjit::arch
