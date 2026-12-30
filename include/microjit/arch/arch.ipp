// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file arch.ipp
 * @brief Out-of-line bodies for `arch.hpp`, which includes this inside `namespace microjit::arch`. Never included
 * directly.
 */

MICROJIT_API reloco::string_view arch_name(arch_id arch) noexcept {
  switch (arch) {
  case arch_id::x86:
    return "x86";
  case arch_id::x86_64:
    return "x86_64";
  case arch_id::arm:
    return "arm";
  case arch_id::thumb:
    return "thumb";
  case arch_id::aarch64:
    return "aarch64";
  case arch_id::riscv32:
    return "riscv32";
  case arch_id::riscv64:
    return "riscv64";
  }
  return "unknown";
}
