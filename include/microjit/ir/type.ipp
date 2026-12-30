// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file type.ipp
 * @brief Out-of-line bodies for `type.hpp`, which includes this inside `namespace microjit::ir`.
 */

MICROJIT_API reloco::string_view type_name(type t) noexcept {
  switch (t) {
  case type::i1:
    return "i1";
  case type::i8:
    return "i8";
  case type::i16:
    return "i16";
  case type::i32:
    return "i32";
  case type::i64:
    return "i64";
  case type::f32:
    return "f32";
  case type::f64:
    return "f64";
  case type::ptr:
    return "ptr";
  }
  return "unknown";
}
