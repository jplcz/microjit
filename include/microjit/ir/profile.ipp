// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file profile.ipp
 * @brief Out-of-line bodies for `profile.hpp`, which includes this inside `namespace microjit::ir`.
 */

MICROJIT_API reloco::result<group_set> try_enable(const profile &p, group_set extra) noexcept {
  if (!(p.required | p.optional).contains(extra)) {
    return reloco::unexpected(reloco::error::invalid_argument);
  }
  return p.required | extra;
}

MICROJIT_API reloco::optional<profile> find_profile(reloco::string_view name, unsigned number) noexcept {
  const reloco::array<profile, 3> all{{profiles::embedded_1, profiles::kernel_1, profiles::application_1}};
  for (const profile &p : all) {
    if (p.name == name && p.number == number) {
      return p;
    }
  }
  return reloco::nullopt;
}

MICROJIT_API reloco::string_view group_name(group g) noexcept {
  switch (g) {
  case group::base:
    return "base";
  case group::long_:
    return "long";
  case group::atomic:
    return "atomic";
  case group::atomic_long:
    return "atomic_long";
  case group::float_:
    return "float";
  case group::double_:
    return "double";
  case group::vector:
    return "vector";
  case group::fault:
    return "fault";
  }
  return "unknown";
}
