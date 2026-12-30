// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file profile.hpp
 * @brief Profiles: named, frozen sets of operations, as RVA23 is for RISC-V (docs/ir-design.md, section 3).
 *
 * A module names the profile it is written for and the optional groups it needs. Only the application profile has
 * floating point.
 *
 * @code
 * using namespace microjit::ir;
 * auto allowed = try_enable(profiles::kernel_1, group::atomic_long);  // base, long, atomic, atomic_long
 * auto refused = try_enable(profiles::kernel_1, group::float_);       // invalid_argument: not optional there
 * allowed->contains(required_group(type::f32));                       // false: an f32 value is an error
 * @endcode
 */

#include <microjit/detail/compat.hpp>
#include <microjit/ir/type.hpp>

#include <reloco/array.hpp>
#include <reloco/error.hpp>
#include <reloco/flag_set.hpp>
#include <reloco/optional.hpp>
#include <reloco/string_view.hpp>

#include <cstdint>

namespace microjit::ir {

/** @brief Operations that are supported together or not at all. */
enum class group : std::uint16_t {
  base = 1U << 0U,        ///< `i1` to `i32`, `ptr`, memory, control flow, calls, guards, slow blocks.
  long_ = 1U << 1U,       ///< `i64`.
  atomic = 1U << 2U,      ///< Atomics up to 32 bits, and `fence`.
  atomic_long = 1U << 3U, ///< Atomics on `i64`.
  float_ = 1U << 4U,      ///< `f32`.
  double_ = 1U << 5U,     ///< `f64`.
  vector = 1U << 6U,      ///< `v128` (planned).
  fault = 1U << 7U,       ///< `on_fault` (planned).
};

} // namespace microjit::ir

template <> struct reloco::flag_set_traits<microjit::ir::group> {
  static constexpr std::uint16_t all = 0xFF;
};

namespace microjit::ir {

RELOCO_FLAG_SET_OPERATORS(group)

using group_set = reloco::flag_set<group>;

/** @brief One published profile. It never changes; a later number contains everything that an earlier one requires. */
struct profile {
  reloco::string_view name{}; ///< Without the number: `"application"`.
  unsigned number = 0;
  group_set required{}; ///< Always there.
  group_set optional{}; ///< There if a module asks for it and the code generator has it.
};

namespace profiles {

/// Microcontrollers and small 32-bit systems.
inline constexpr profile embedded_1{"embedded", 1, group_set(group::base), group::long_ | group::atomic};
/// Kernels, where nobody has saved the floating-point registers.
inline constexpr profile kernel_1{"kernel", 1, group::base | group::long_ | group::atomic,
                                  group::atomic_long | group::fault};
/// Programs on application processors.
inline constexpr profile application_1{
    "application", 1, group::base | group::long_ | group::atomic | group::atomic_long | group::float_ | group::double_,
    group::vector | group::fault};

} // namespace profiles

/** @brief What a module may use: the required groups of @p p and @p extra, which must be groups that @p p names. */
[[nodiscard]] MICROJIT_API reloco::result<group_set> try_enable(const profile &p, group_set extra = {}) noexcept;

/** @brief The profile that the text format calls @p name `.` @p number; empty if there is none. */
[[nodiscard]] MICROJIT_API reloco::optional<profile> find_profile(reloco::string_view name, unsigned number) noexcept;

/** @brief The group as the text format writes it (`"atomic_long"`). */
[[nodiscard]] MICROJIT_API reloco::string_view group_name(group g) noexcept;

/** @brief The group a module needs for values of type @p t. */
[[nodiscard]] constexpr group required_group(type t) noexcept {
  switch (t) {
  case type::i64:
    return group::long_;
  case type::f32:
    return group::float_;
  case type::f64:
    return group::double_;
  default:
    return group::base;
  }
}

#if MICROJIT_SHARED_PROVIDE_DEFINITIONS
#include "profile.ipp"
#endif

} // namespace microjit::ir
