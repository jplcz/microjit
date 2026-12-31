// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file machine_code.hpp
 * @brief What a code generator produces: position-independent code that is not in executable memory yet.
 */

#include <microjit/arch/arch.hpp>
#include <microjit/ir/module.hpp>

#include <reloco/allocator.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/vector.hpp>

#include <cstdint>

namespace microjit::codegen {

/** @brief Bytes of the code that have to become the address of an external, or of the word that a link is, in the size
 * and byte order of the target. */
struct address_slot {
  std::uint32_t at = 0;
  ir::symbol to{};
};

/** @brief A link of the module, and the function that it leads to at first. */
struct link_slot {
  ir::symbol link{};
  ir::symbol resolver{};
};

/** @brief From @p at on, up to the next one, the code belongs to the source position @p number (`src`). */
struct source_position {
  static constexpr std::uint32_t unknown = ~std::uint32_t{0}; ///< The number of code that belongs to none.

  std::uint32_t at = 0;
  std::uint32_t number = 0;
};

/** @brief The code of a whole module. */
struct RELOCO_OWNER machine_code {
  static constexpr std::uint32_t nowhere = ~std::uint32_t{0};

  explicit machine_code(reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND, arch::arch_id target) noexcept
      : cpu(target), bytes(alloc), entries(alloc), addresses(alloc), links(alloc), positions(alloc) {}

  arch::arch_id cpu;
  reloco::vector<std::uint8_t> bytes;
  reloco::vector<std::uint32_t> entries; ///< By symbol: where its function starts; `nowhere` for externals and links.
  reloco::vector<address_slot> addresses;
  reloco::vector<link_slot> links;
  reloco::vector<source_position> positions; ///< In ascending order.
};

namespace detail {
/** @brief Lists the links of @p m in @p out. */
[[nodiscard]] inline reloco::result<void> try_list_links(const ir::module &m, machine_code &out) noexcept {
  for (std::uint32_t i = 0; i < m.symbols().size(); ++i) {
    if (m.symbols()[i].kind == ir::symbol_kind::link) {
      RELOCO_RETURN_IF_ERROR(out.links.try_push_back(link_slot{ir::symbol{i}, ir::symbol{m.symbols()[i].body}}));
    }
  }
  return {};
}
} // namespace detail

} // namespace microjit::codegen
