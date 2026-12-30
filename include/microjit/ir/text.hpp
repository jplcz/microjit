// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file text.hpp
 * @brief The IR as text: a printer and a parser (docs/ir-design.md, section 11).
 *
 * @code
 * auto m = ir::parse("profile embedded.1  func @f(%a: i32) -> i32 { ^entry: ret %a }", alloc);
 * if (!m) {
 *   microfmt::format_to(log, "{}", m.error());   // line:column: message
 * }
 * auto printed = ir::try_print(log, m.value(), alloc);
 * @endcode
 *
 * Text may come from anyone. A mistake in it is reported where it is, never by an assertion; nothing recurses; and
 * `limits` bounds what it can use. Printing a parsed module and parsing that again changes nothing.
 */

#include <microjit/detail/compat.hpp>
#include <microjit/ir/builder.hpp>
#include <microjit/ir/eval.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/profile.hpp>
#include <microjit/ir/type.hpp>
#include <microjit/ir/verifier.hpp>

#include <microfmt/microfmt.hpp>
#include <microfmt/parsing/lexer.hpp>
#include <microfmt/parsing/number_parse.hpp>
#include <microfmt/parsing/token_stream.hpp>

#include <reloco/allocator.hpp>
#include <reloco/array.hpp>
#include <reloco/error.hpp>
#include <reloco/expected.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/optional.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>
#include <reloco/tree_map.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>
#include <utility>

namespace microjit::ir {

/** @brief Why a text was refused, and where. */
struct text_error {
  reloco::error code = reloco::error::invalid_argument;
  const char *RELOCO_STATIC_STR message = "";
  std::uint32_t line = 0;   ///< From 1.
  std::uint32_t column = 0; ///< From 1, in bytes.
};

/**
 * @brief Writes @p m to @p out as a text that `parse` reads. Values and blocks are numbered.
 *
 * Every function must pass `verify`; `invalid_argument` if one does not, after what comes before it has been written.
 */
[[nodiscard]] MICROJIT_API reloco::result<void> try_print(const microfmt::sink &out, const module &m,
                                                          reloco::allocator_ref alloc) noexcept;

/** @brief The module that @p text describes, verified. It does not refer to @p text. */
[[nodiscard]] MICROJIT_API reloco::expected<module, text_error>
parse(reloco::string_view text, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND, limits most = {}) noexcept;

/**
 * @brief Adds what @p text describes to @p m, whose functions and regions it may use.
 *
 * A region that @p m has already may be declared again in the same way. The `profile` line may be left out; if it is
 * there, it must not ask for more than @p m has. After an error, @p m may contain a part of the text and is only good
 * for being destroyed.
 */
[[nodiscard]] MICROJIT_API reloco::expected<void, text_error> parse_into(module &m, reloco::string_view text) noexcept;

#if MICROJIT_SHARED_PROVIDE_DEFINITIONS
#include "text.ipp"
#endif

} // namespace microjit::ir

/** @brief `line:column: message`. */
template <> struct microfmt::formatter<microjit::ir::text_error> {
  constexpr void parse(format_parse_context &) noexcept {}
  void format(const microjit::ir::text_error &e, const sink &out) const noexcept {
    microfmt::format_to(out, "{}:{}: {}", e.line, e.column, e.message);
  }
};
