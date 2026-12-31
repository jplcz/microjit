// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file module.ipp
 * @brief Out-of-line bodies for `module.hpp`, which includes this inside `namespace microjit::ir`.
 */

namespace detail {

/** @brief The text format can write @p name after an `@`. */
[[nodiscard]] constexpr bool is_name(reloco::string_view name) noexcept {
  for (const char c : name) {
    const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    if (!letter && !(c >= '0' && c <= '9') && c != '_' && c != '.' && c != '$') {
      return false;
    }
  }
  return !name.empty() && name.size() <= 4096U;
}

} // namespace detail

MICROJIT_API reloco::optional<symbol> module::find(reloco::string_view wanted) const noexcept {
  for (std::size_t i = 0; i < symbols_.size(); ++i) {
    if (name(symbols_[i]) == wanted) {
      return symbol{static_cast<std::uint32_t>(i)};
    }
  }
  return reloco::nullopt;
}

MICROJIT_API reloco::result<region> module::try_add_region(reloco::string_view name, region_kind kind) noexcept {
  if (!detail::is_name(name) || regions_.size() >= 64U) {
    return reloco::unexpected(reloco::error::invalid_argument);
  }
  for (const region_info &r : regions_) {
    if (this->name(r) == name) {
      return reloco::unexpected(reloco::error::already_exists);
    }
  }
  const region_info info{static_cast<std::uint32_t>(names_.size()), static_cast<std::uint32_t>(name.size()), kind};
  RELOCO_RETURN_IF_ERROR(names_.try_append(reloco::span<const char>(name.data(), name.size())));
  RELOCO_RETURN_IF_ERROR(regions_.try_push_back(info));
  return region{static_cast<std::uint32_t>(regions_.size() - 1U)};
}

MICROJIT_API reloco::result<signature> module::try_add_signature(reloco::span<const type> parameters,
                                                                 reloco::span<const type> results) noexcept {
  constexpr std::size_t most = 256; // as many as anybody needs, and far from the limits of the fields
  if (parameters.size() > most || results.size() > most) {
    return reloco::unexpected(reloco::error::invalid_argument);
  }
  for (const auto &list : {parameters, results}) {
    for (const type t : list) {
      if (!groups_.contains(required_group(t))) {
        return reloco::unexpected(reloco::error::invalid_argument);
      }
    }
  }
  const signature s{static_cast<std::uint32_t>(types_.size()), static_cast<std::uint16_t>(parameters.size()),
                    static_cast<std::uint16_t>(results.size())};
  RELOCO_RETURN_IF_ERROR(types_.try_append(parameters));
  RELOCO_RETURN_IF_ERROR(types_.try_append(results));
  return s;
}

MICROJIT_API reloco::result<symbol> module::try_add_symbol(reloco::string_view name, symbol_info info) noexcept {
  if (!detail::is_name(name) || symbols_.size() >= most_.symbols) {
    return reloco::unexpected(reloco::error::invalid_argument);
  }
  if (find(name).has_value()) {
    return reloco::unexpected(reloco::error::already_exists);
  }
  info.name = static_cast<std::uint32_t>(names_.size());
  info.name_size = static_cast<std::uint32_t>(name.size());
  RELOCO_RETURN_IF_ERROR(names_.try_append(reloco::span<const char>(name.data(), name.size())));
  RELOCO_RETURN_IF_ERROR(symbols_.try_push_back(info));
  return symbol{static_cast<std::uint32_t>(symbols_.size() - 1U)};
}

MICROJIT_API reloco::result<symbol> module::try_add_external(reloco::string_view name,
                                                             reloco::span<const type> parameters,
                                                             reloco::span<const type> results,
                                                             effects touches) noexcept {
  symbol_info info;
  info.shape = RELOCO_TRY(try_add_signature(parameters, results));
  info.touches = touches;
  return try_add_symbol(name, info);
}

MICROJIT_API reloco::result<symbol> module::try_add_link(reloco::string_view name, symbol resolver) noexcept {
  if (resolver.index >= symbols_.size() || symbols_[resolver.index].kind != symbol_kind::internal) {
    return reloco::unexpected(reloco::error::invalid_argument);
  }
  symbol_info info;
  info.kind = symbol_kind::link;
  info.shape = symbols_[resolver.index].shape;
  info.body = resolver.index;
  return try_add_symbol(name, info);
}

MICROJIT_API reloco::result<symbol> module::try_add_function(reloco::string_view name,
                                                             reloco::span<const type> parameters,
                                                             reloco::span<const type> results,
                                                             symbol_kind kind) noexcept {
  if (!has_body(kind)) {
    return reloco::unexpected(reloco::error::invalid_argument);
  }
  symbol_info info;
  info.kind = kind;
  info.shape = RELOCO_TRY(try_add_signature(parameters, results));
  info.body = static_cast<std::uint32_t>(functions_.size());
  signature entry = info.shape;
  entry.result_count = 0;
  // The function first: a symbol without its body must not remain if memory runs out in between.
  RELOCO_RETURN_IF_ERROR(
      functions_.try_push_back(function(alloc_, symbol{static_cast<std::uint32_t>(symbols_.size())})));
  const reloco::result<block> first = try_add_block(info.body, block_kind::normal, entry);
  const reloco::result<symbol> added = first ? try_add_symbol(name, info) : reloco::unexpected(first.error());
  if (!added) {
    RELOCO_RETURN_IF_ERROR(functions_.try_pop_back());
  }
  return added;
}

MICROJIT_API reloco::result<block> module::try_add_block(std::uint32_t body, block_kind kind,
                                                         signature shape) noexcept {
  function &f = functions_[body];
  if (f.blocks_.size() >= most_.blocks) {
    return reloco::unexpected(reloco::error::invalid_argument);
  }
  block_info info;
  info.kind = kind;
  info.shape = shape;
  info.first_parameter = static_cast<std::uint32_t>(f.values_.size());
  const auto index = static_cast<std::uint32_t>(f.blocks_.size());
  for (std::size_t i = 0; i < shape.parameter_count; ++i) {
    RELOCO_RETURN_IF_ERROR(f.try_add_value(value_kind::parameter, types_[shape.first + i], index));
  }
  RELOCO_RETURN_IF_ERROR(f.blocks_.try_push_back(info));
  return block{index};
}

MICROJIT_API reloco::result<value> function::try_add_constant(type t, std::uint64_t bits) noexcept {
  // Looking at all values would take long.
  constexpr std::size_t lately = 32;
  const std::size_t count = values_.size();
  for (std::size_t i = count; i-- > (count > lately ? count - lately : 0U);) {
    const value_info &info = values_[i];
    if (info.kind == value_kind::constant && info.of == t && constants_[info.definition] == bits) {
      return value{static_cast<std::uint32_t>(i)};
    }
  }
  const auto definition = static_cast<std::uint32_t>(constants_.size());
  RELOCO_RETURN_IF_ERROR(constants_.try_push_back(bits));
  RELOCO_RETURN_IF_ERROR(try_add_value(value_kind::constant, t, definition));
  return value{static_cast<std::uint32_t>(count)};
}

MICROJIT_API reloco::result<void> function::try_append(const instruction &in) noexcept {
  const auto index = static_cast<std::uint32_t>(instructions_.size());
  RELOCO_RETURN_IF_ERROR(instructions_.try_push_back(in));
  block_info &b = blocks_[in.parent];
  if (b.last == handle<void>::none) {
    b.first = index;
  } else {
    instructions_[b.last].next = index;
  }
  b.last = index;
  return {};
}
