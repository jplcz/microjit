// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file module.hpp
 * @brief The IR in memory: arrays and 32-bit indices (docs/ir-design.md, section 13).
 *
 * A module is made with `builder.hpp` and checked with `verifier.hpp`. This header is what reads it: printers,
 * interpreters and code generators.
 */

#include <microjit/detail/compat.hpp>
#include <microjit/ir/eval.hpp>
#include <microjit/ir/profile.hpp>
#include <microjit/ir/type.hpp>

#include <reloco/allocator.hpp>
#include <reloco/error.hpp>
#include <reloco/flat_hash_map.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/optional.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>

namespace microjit::ir {

namespace detail {
class function_optimizer;
class loop_optimizer;
class variable_resolver;
class long_lowering;
} // namespace detail

/** @brief A typed index. It is copied freely and stays valid while its module or function grows. */
template <class Tag> struct handle {
  static constexpr std::uint32_t none = ~std::uint32_t{0};
  std::uint32_t index = none;

  [[nodiscard]] constexpr bool valid() const noexcept { return index != none; }
  [[nodiscard]] friend constexpr bool operator==(handle a, handle b) noexcept { return a.index == b.index; }
  [[nodiscard]] friend constexpr bool operator!=(handle a, handle b) noexcept { return a.index != b.index; }
};

using value = handle<struct value_tag>;   ///< Of one function.
using block = handle<struct block_tag>;   ///< Of one function.
using region = handle<struct region_tag>; ///< Of a module.
using symbol = handle<struct symbol_tag>; ///< A function or an external of a module.

/** @brief What an instruction does. Families that share their rules are one opcode; `instruction::sub` selects. */
enum class opcode : std::uint8_t {
  integer,    ///< `sub`: `int_op`.
  unary,      ///< `sub`: `int_unary_op`.
  icmp,       ///< `sub`: `int_cond`; `of` is the type of the operands.
  overflow,   ///< `sub`: `overflow_op`.
  add_carry,  ///< a, b, carry.
  sub_borrow, ///< a, b, borrow.
  select,     ///< condition, a, b.
  zext,       ///< `of` is the type of the result, here and in the next two.
  sext,
  trunc,
  ptrtoint,       ///< `of` is the type of the result: the address, cut or zero-extended to it.
  inttoptr,       ///< `of` is the type of the operand, which is cut or zero-extended to an address.
  ptradd,         ///< pointer, index; the index is zero-extended.
  ptradd_s,       ///< The same, sign-extended.
  stack_slot,     ///< size, alignment; gives the address. Only in the entry block.
  load,           ///< region, offset, pointer; with `has_slow` also condition, target.
  store,          ///< region, offset, value, pointer; with `has_slow` also condition, target.
  detour,         ///< condition, value, target.
  atomic_load,    ///< As `load`. This and the next four: `sub` has the `memory_order`, see `order_of`.
  atomic_store,   ///< As `store`.
  atomic_rmw,     ///< The same, and gives what was there. `sub` also has the `atomic_op`.
  atomic_cmpxchg, ///< region, offset, expected, wanted, pointer; with `has_slow` also condition, target.
  fence,
  call,               ///< symbol, arguments.
  call_indirect,      ///< The same, and last the address; it is called as the symbol would be.
  guard,              ///< condition, target.
  source,             ///< A position of the frontend's, for what follows.
  br,                 ///< target. This and what follows end a block.
  br_if,              ///< condition, target, target.
  switch_,            ///< value, target; then for each case the lower and the upper half of its number, target.
  ret,                ///< values.
  tail_call,          ///< symbol, arguments.
  tail_call_indirect, ///< The same, and last the address.
  resume,             ///< values.
  trap,
};

[[nodiscard]] constexpr bool is_terminator(opcode op) noexcept { return op >= opcode::br; }

/** @brief A call that comes back; its first operand is a symbol. */
[[nodiscard]] constexpr bool is_call(opcode op) noexcept { return op == opcode::call || op == opcode::call_indirect; }
[[nodiscard]] constexpr bool is_tail_call(opcode op) noexcept {
  return op == opcode::tail_call || op == opcode::tail_call_indirect;
}
/** @brief The last operand is the address to call. */
[[nodiscard]] constexpr bool is_indirect(opcode op) noexcept {
  return op == opcode::call_indirect || op == opcode::tail_call_indirect;
}

[[nodiscard]] constexpr bool is_atomic(opcode op) noexcept {
  return op >= opcode::atomic_load && op <= opcode::atomic_cmpxchg;
}
/** @brief It names a region and an address, and may have a slow block. */
[[nodiscard]] constexpr bool is_access(opcode op) noexcept {
  return op == opcode::load || op == opcode::store || is_atomic(op);
}
/** @brief The operand of an access that is the pointer. The values it takes are between the second operand and this. */
[[nodiscard]] constexpr std::uint32_t pointer_operand(opcode op) noexcept {
  return op == opcode::load || op == opcode::atomic_load ? 2U : op == opcode::atomic_cmpxchg ? 4U : 3U;
}

/** @brief What `atomic_rmw` does with the memory and its operand, as the `int_op` of that name; `xchg` stores it. */
enum class atomic_op : std::uint8_t { add, and_, or_, xor_, xchg, umin, umax, smin, smax };

/** @brief What other threads see of the accesses before and after an atomic one, as in C++. */
enum class memory_order : std::uint8_t { relaxed, acquire, release, acq_rel, seq_cst };

[[nodiscard]] constexpr bool acquires(memory_order o) noexcept {
  return o == memory_order::acquire || o >= memory_order::acq_rel;
}
[[nodiscard]] constexpr bool releases(memory_order o) noexcept { return o >= memory_order::release; }

/** @brief Limits of a `stack_slot`. */
inline constexpr std::uint32_t most_slot_size = std::uint32_t{1} << 20U;
inline constexpr std::uint32_t most_slot_alignment = 16;

/** @brief Attributes of an instruction, `instruction::flags`. */
enum class attribute : std::uint8_t {
  aligned = 1U << 0U,
  little = 1U << 1U, ///< Byte order; without this and `big`, the machine's.
  big = 1U << 2U,
  volatile_ = 1U << 3U,
  has_slow = 1U << 4U, ///< Set by the builder: the access has a condition and a slow block.
};

} // namespace microjit::ir

template <> struct reloco::flag_set_traits<microjit::ir::attribute> {
  static constexpr std::uint8_t all = 0x1F;
};

namespace microjit::ir {

RELOCO_FLAG_SET_OPERATORS(attribute)

using attributes = reloco::flag_set<attribute>;

/**
 * @brief One instruction. Its operands are a range of `function::operands`: the words that `opcode` lists, where a
 * target is a block, the number of arguments, and the arguments.
 */
struct instruction {
  opcode op = opcode::trap;
  type of = type::i32;
  std::uint8_t sub = 0;
  attributes flags{};
  std::uint32_t first_operand = 0;
  std::uint16_t operand_count = 0;
  std::uint16_t result_count = 0;
  std::uint32_t first_result = 0; ///< Results are consecutive values.
  std::uint32_t next = handle<void>::none;
  std::uint32_t parent = 0; ///< The block.
};

/** @brief `instruction::sub` of an atomic access or a `fence`. */
[[nodiscard]] constexpr std::uint8_t atomic_sub(memory_order order, atomic_op op = atomic_op::add) noexcept {
  return static_cast<std::uint8_t>(static_cast<unsigned>(order) << 4U | static_cast<unsigned>(op));
}
[[nodiscard]] constexpr memory_order order_of(const instruction &in) noexcept {
  return static_cast<memory_order>(in.sub >> 4U);
}
[[nodiscard]] constexpr atomic_op atomic_op_of(const instruction &in) noexcept {
  return static_cast<atomic_op>(in.sub & 0xFU);
}

/** @brief How many arguments a call or tail call passes. They start at its operand 1. */
[[nodiscard]] constexpr std::uint32_t argument_count(const instruction &in) noexcept {
  const std::uint32_t others = is_indirect(in.op) ? 2U : 1U;
  return in.operand_count > others ? in.operand_count - others : 0U;
}

enum class value_kind : std::uint8_t { constant, parameter, result };

struct value_info {
  std::uint32_t definition = 0; ///< The constant, block or instruction, by `kind`.
  type of = type::i32;
  value_kind kind = value_kind::constant;
};

enum class block_kind : std::uint8_t {
  normal,
  exit, ///< Leaves the function; may be the target of a `guard`.
  slow, ///< Comes back with `resume`.
};

/** @brief Types of parameters and results, a range of `module::types`. */
struct signature {
  std::uint32_t first = 0;
  std::uint16_t parameter_count = 0;
  std::uint16_t result_count = 0;
};

struct block_info {
  block_kind kind = block_kind::normal;
  signature shape{};                 ///< Only slow blocks have results.
  std::uint32_t first_parameter = 0; ///< Parameters are consecutive values.
  std::uint32_t first = handle<void>::none;
  std::uint32_t last = handle<void>::none;
};

enum class symbol_kind : std::uint8_t {
  external,
  internal, ///< A function that generated code calls.
  host,     ///< A function that C++ calls.
  link,     ///< A place that has the address of a function like an internal one, and gets another while code runs.
};

/** @brief There is a function in the module: `symbol_info::body`. */
[[nodiscard]] constexpr bool has_body(symbol_kind kind) noexcept {
  return kind == symbol_kind::internal || kind == symbol_kind::host;
}
/** @brief Is called in the way of generated code, not in that of the platform's C++. */
[[nodiscard]] constexpr bool is_called_internally(symbol_kind kind) noexcept {
  return kind == symbol_kind::internal || kind == symbol_kind::link;
}

/** @brief What a call may touch: one bit per region. The default is everything. */
struct effects {
  std::uint64_t reads = ~std::uint64_t{0};
  std::uint64_t writes = ~std::uint64_t{0};

  /** @brief Only the arguments decide the results, and nothing else happens: a call can be left out or shared. */
  [[nodiscard]] constexpr bool pure() const noexcept { return reads == 0U && writes == 0U; }
};

struct symbol_info {
  std::uint32_t name = 0;
  std::uint32_t name_size = 0;
  symbol_kind kind = symbol_kind::external;
  signature shape{};
  effects touches{};
  std::uint32_t body = 0; ///< The function; for a link, the symbol of its resolver; nothing for an external.
};

enum class region_kind : std::uint8_t {
  shared,    ///< Other threads may use it, too.
  read_only, ///< Nothing writes it while the code runs.
  /** Only the code and what it calls use it while the code runs. Whatever a function loads or stores there, at a
   * distance from one of its arguments, may be loaded and stored at any time while it runs. */
  private_,
};

struct region_info {
  std::uint32_t name = 0;
  std::uint32_t name_size = 0;
  region_kind kind = region_kind::shared;
};

/** @brief What a module may grow to, so that untrusted input cannot use up the memory. */
struct limits {
  std::uint32_t instructions = 1U << 20U; ///< Per function; also bounds its values and constants, eightfold.
  std::uint32_t blocks = 1U << 14U;       ///< Per function.
  std::uint32_t symbols = 1U << 12U;
};

/** @brief Something that a `builder` remembers a value for, which may be another one at each place. */
using variable = handle<struct variable_tag>;

namespace detail {

/** @brief Bytes that an access of type @p t may touch. A pointer has 4 or 8, by the target. */
[[nodiscard]] constexpr std::int64_t most_bytes(type t) noexcept {
  return t == type::f32 ? 4 : !is_integer(t) ? 8 : t <= type::i8 ? 1 : static_cast<std::int64_t>(integer_bits(t) / 8U);
}

/** @brief Bytes that an access of type @p t touches at least. */
[[nodiscard]] constexpr std::int64_t least_bytes(type t) noexcept { return t == type::ptr ? 4 : most_bytes(t); }

/** @brief A place in memory. */
struct cell {
  std::uint32_t where = 0; ///< The region.
  std::uint32_t base = 0;
  std::int32_t offset = 0;
  type of = type::i32;
  attributes order{};
};

[[nodiscard]] constexpr bool same_cell(const cell &a, const cell &b) noexcept {
  return a.where == b.where && a.base == b.base && a.offset == b.offset && a.of == b.of && a.order == b.order;
}
/** @brief They may have a byte in common. */
[[nodiscard]] constexpr bool may_touch(const cell &a, const cell &b) noexcept {
  if (a.where != b.where || a.base != b.base) {
    return a.where == b.where;
  }
  const std::int64_t apart = std::int64_t{b.offset} - a.offset;
  // Addresses of 32 bits wrap around.
  constexpr std::int64_t most = 0x7FFFFFFF;
  return apart > most || apart < -most || (apart < most_bytes(a.of) && -apart < most_bytes(b.of));
}
/** @brief All that @p a touches is touched by @p b. */
[[nodiscard]] constexpr bool is_inside(const cell &a, const cell &b) noexcept {
  const std::int64_t apart = std::int64_t{a.offset} - b.offset;
  return a.where == b.where && a.base == b.base &&
         ((apart == 0 && a.of == b.of) || (apart >= 0 && apart + most_bytes(a.of) <= least_bytes(b.of)));
}

/** @brief One variable in one block. */
struct variable_cell {
  static constexpr std::uint32_t none = handle<void>::none;

  std::uint32_t in = 0;
  std::uint32_t of = 0;
  std::uint32_t latest = none;  ///< Its value where the block is appended to; none if that is not known yet.
  std::uint32_t entered = none; ///< Stands for its value at the start of the block, if something needs that.
  std::uint32_t read_in = none; ///< A block with the `get` that needs `entered`.
  std::uint32_t first_set = 0;  ///< Its part of the sorted `variable_set`s, once they are.
  std::uint32_t set_count = 0;
  std::uint32_t latest_at = 0; ///< The number of instructions when `latest` was found out, if there is a home.
};

/** @brief From the instruction @p at on, which may not be there yet, the variable of @p cell is @p to in its block. */
struct variable_set {
  std::uint32_t cell = 0;
  std::uint32_t at = 0;
  std::uint32_t to = 0;
  bool is_read = false; ///< Rather, `to` stands for what a variable with a home is there.
};

/** @brief Where the variable @p of is when nothing can see the difference. */
struct variable_home {
  cell at{};
  attributes flags{};
  std::uint32_t of = 0;
};

/** @brief What a `builder` knows about the variables of a function that is not finished. */
class RELOCO_OWNER variable_table {
public:
  explicit variable_table(reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : types(alloc), cells(alloc), sets(alloc), homes(alloc), home_of(alloc), last_effect(alloc), numbers_(alloc) {}

  /** @brief The index of the cell of @p v in @p b, which is added if it is new. */
  [[nodiscard]] reloco::result<std::uint32_t> try_cell(std::uint32_t b, std::uint32_t v) noexcept {
    const std::uint64_t key = std::uint64_t{b} << 32U | v;
    if (const auto found = numbers_.try_at(key); found) {
      return found.value();
    }
    const auto index = static_cast<std::uint32_t>(cells.size());
    variable_cell added;
    added.in = b;
    added.of = v;
    RELOCO_RETURN_IF_ERROR(cells.try_push_back(added));
    const auto listed = numbers_.try_insert(key, index);
    if (!listed) {
      return reloco::unexpected(listed.error());
    }
    return index;
  }

  reloco::vector<type> types; ///< By variable.
  reloco::vector<variable_cell> cells;
  reloco::vector<variable_set> sets; ///< In the order in which they were made.
  reloco::vector<variable_home> homes;
  reloco::vector<std::uint32_t> home_of;     ///< By variable: the index of its home, or none.
  reloco::vector<std::uint32_t> last_effect; ///< By block: after which instruction a home may have been written, or 0.

private:
  struct mixed {
    [[nodiscard]] std::size_t operator()(std::uint64_t key) const noexcept {
      const std::uint64_t product = key * 0x9E3779B97F4A7C15U;
      return static_cast<std::size_t>(product ^ product >> 32U);
    }
  };

  reloco::flat_hash_map<std::uint64_t, std::uint32_t, mixed> numbers_; ///< By block and variable.
};

} // namespace detail

/** @brief The body of one function. Block 0 is the entry; its parameters are the function's. */
class RELOCO_OWNER function {
public:
  explicit function(reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND, symbol self) noexcept
      : self_(self), blocks_(alloc), instructions_(alloc), values_(alloc), constants_(alloc), operands_(alloc),
        variables_(alloc) {}

  [[nodiscard]] symbol self() const noexcept { return self_; }
  [[nodiscard]] reloco::span<const block_info> blocks() const noexcept RELOCO_LIFETIMEBOUND { return blocks_; }
  [[nodiscard]] reloco::span<const instruction> instructions() const noexcept RELOCO_LIFETIMEBOUND {
    return instructions_;
  }
  [[nodiscard]] reloco::span<const value_info> values() const noexcept RELOCO_LIFETIMEBOUND { return values_; }
  /** @brief The bits of the constants. */
  [[nodiscard]] reloco::span<const std::uint64_t> constants() const noexcept RELOCO_LIFETIMEBOUND { return constants_; }
  [[nodiscard]] reloco::span<const std::uint32_t> operands(const instruction &in) const noexcept RELOCO_LIFETIMEBOUND {
    return reloco::span<const std::uint32_t>(operands_).subspan(in.first_operand, in.operand_count);
  }

private:
  friend class module;
  friend class builder;
  friend class detail::function_optimizer;
  friend class detail::loop_optimizer;
  friend class detail::variable_resolver;

  [[nodiscard]] reloco::result<void> try_add_value(value_kind kind, type t, std::uint32_t definition) noexcept {
    return values_.try_push_back(value_info{definition, t, kind});
  }
  [[nodiscard]] reloco::result<void> try_add_operand(std::uint32_t word) noexcept {
    return operands_.try_push_back(word);
  }
  /** @brief The constant of type @p t with @p bits, which must fit it: an existing one, if it was added lately. */
  [[nodiscard]] MICROJIT_API reloco::result<value> try_add_constant(type t, std::uint64_t bits) noexcept;
  /** @brief Appends @p in to its block. */
  [[nodiscard]] MICROJIT_API reloco::result<void> try_append(const instruction &in) noexcept;

  symbol self_;
  reloco::vector<block_info> blocks_;
  reloco::vector<instruction> instructions_;
  reloco::vector<value_info> values_;
  reloco::vector<std::uint64_t> constants_;
  reloco::vector<std::uint32_t> operands_;
  detail::variable_table variables_; ///< Nothing once `builder::finish` is done.
};

namespace detail {
/** @brief What the load or store @p in accesses. */
[[nodiscard]] inline cell cell_of(const function &f, const instruction &in) noexcept {
  const reloco::span<const std::uint32_t> words = f.operands(in);
  return cell{words[0], words[pointer_operand(in.op)], static_cast<std::int32_t>(words[1]), in.of,
              in.flags & (attribute::little | attribute::big)};
}
} // namespace detail

/** @brief Regions, externals and functions that are compiled together. All memory comes from the given allocator. */
class RELOCO_OWNER module {
public:
  /** @brief An empty module for @p p with the groups @p extra; `invalid_argument` if @p p does not offer them. */
  [[nodiscard]] static reloco::result<module> try_create(reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                         const profile &p, group_set extra = {},
                                                         limits most = {}) noexcept {
    const group_set enabled = RELOCO_TRY(try_enable(p, extra));
    return module(alloc, p, enabled, most);
  }

  /** @brief Adds a region, of which there can be 64. Names are unique among regions and among symbols, and
   * consist of letters, digits, `_`, `.` and `$`. */
  [[nodiscard]] MICROJIT_API reloco::result<region> try_add_region(reloco::string_view name,
                                                                   region_kind kind = region_kind::shared) noexcept;
  /** @brief Declares a host function. */
  [[nodiscard]] MICROJIT_API reloco::result<symbol> try_add_external(reloco::string_view name,
                                                                     reloco::span<const type> parameters,
                                                                     reloco::span<const type> results,
                                                                     effects touches = {}) noexcept;
  /** @brief Adds a function with an empty entry block, to be filled by a `builder`. */
  [[nodiscard]] MICROJIT_API reloco::result<symbol> try_add_function(reloco::string_view name,
                                                                     reloco::span<const type> parameters,
                                                                     reloco::span<const type> results,
                                                                     symbol_kind kind = symbol_kind::internal) noexcept;
  /**
   * @brief Adds a link, which is called like @p resolver, an internal function, and leads there at first.
   *
   * Once the code is placed, `placed_code::set_link` makes it lead elsewhere.
   */
  [[nodiscard]] MICROJIT_API reloco::result<symbol> try_add_link(reloco::string_view name, symbol resolver) noexcept;

  [[nodiscard]] const profile &written_for() const noexcept RELOCO_LIFETIMEBOUND { return profile_; }
  [[nodiscard]] reloco::allocator_ref allocator() const noexcept { return alloc_; }
  [[nodiscard]] group_set groups() const noexcept { return groups_; }
  [[nodiscard]] const limits &most() const noexcept RELOCO_LIFETIMEBOUND { return most_; }
  [[nodiscard]] reloco::span<const region_info> regions() const noexcept RELOCO_LIFETIMEBOUND { return regions_; }
  [[nodiscard]] reloco::span<const symbol_info> symbols() const noexcept RELOCO_LIFETIMEBOUND { return symbols_; }
  [[nodiscard]] reloco::span<const function> functions() const noexcept RELOCO_LIFETIMEBOUND { return functions_; }

  [[nodiscard]] reloco::span<const type> parameters(signature s) const noexcept RELOCO_LIFETIMEBOUND {
    return reloco::span<const type>(types_).subspan(s.first, s.parameter_count);
  }
  [[nodiscard]] reloco::span<const type> results(signature s) const noexcept RELOCO_LIFETIMEBOUND {
    return reloco::span<const type>(types_).subspan(s.first).subspan(s.parameter_count, s.result_count);
  }
  [[nodiscard]] reloco::string_view name(const symbol_info &s) const noexcept RELOCO_LIFETIMEBOUND {
    return reloco::string_view(names_.data(), names_.size()).substr(s.name, s.name_size);
  }
  [[nodiscard]] reloco::string_view name(const region_info &r) const noexcept RELOCO_LIFETIMEBOUND {
    return reloco::string_view(names_.data(), names_.size()).substr(r.name, r.name_size);
  }
  [[nodiscard]] MICROJIT_API reloco::optional<symbol> find(reloco::string_view wanted) const noexcept;

private:
  friend class builder;
  friend class detail::function_optimizer;
  friend class detail::loop_optimizer;
  friend class detail::variable_resolver;
  friend class detail::long_lowering;

  explicit module(reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND, const profile &p, group_set groups,
                  limits most) noexcept
      : alloc_(alloc), profile_(p), groups_(groups), most_(most), names_(alloc), types_(alloc), regions_(alloc),
        symbols_(alloc), functions_(alloc) {}

  [[nodiscard]] MICROJIT_API reloco::result<signature> try_add_signature(reloco::span<const type> parameters,
                                                                         reloco::span<const type> results) noexcept;
  [[nodiscard]] MICROJIT_API reloco::result<symbol> try_add_symbol(reloco::string_view name, symbol_info info) noexcept;
  [[nodiscard]] MICROJIT_API reloco::result<block> try_add_block(std::uint32_t body, block_kind kind,
                                                                 signature shape) noexcept;

  reloco::allocator_ref alloc_;
  profile profile_;
  group_set groups_;
  limits most_;
  reloco::vector<char> names_;
  reloco::vector<type> types_;
  reloco::vector<region_info> regions_;
  reloco::vector<symbol_info> symbols_;
  reloco::vector<function> functions_;
};

namespace detail {

/** @brief The types of the results of a slow block, which has at most two, apart from the list that grows. */
[[nodiscard]] inline reloco::array<type, 2> results_of(const module &m, const signature &shape) noexcept {
  reloco::array<type, 2> copied{{type::i32, type::i32}};
  const reloco::span<const type> given = m.results(shape);
  for (std::size_t k = 0; k < given.size() && k < copied.size(); ++k) {
    copied[k] = given[k];
  }
  return copied;
}

/** @brief Goes through the operands of one instruction in order. */
template <class OnValue, class OnTarget> class RELOCO_POINTER operand_walker {
public:
  operand_walker(reloco::span<const std::uint32_t> words RELOCO_LIFETIMEBOUND, OnValue &on_value RELOCO_LIFETIMEBOUND,
                 OnTarget &on_target RELOCO_LIFETIMEBOUND) noexcept
      : words_(words), on_value_(on_value), on_target_(on_target) {}

  void skip(std::size_t count) noexcept { at_ += count; }
  void values(std::size_t count) noexcept {
    for (; count > 0U; --count) {
      on_value_(at_++);
    }
  }
  void rest() noexcept { values(words_.size() - at_); }
  [[nodiscard]] bool at_end() const noexcept { return at_ >= words_.size(); }
  void target() noexcept {
    const std::size_t at = at_;
    const std::uint32_t count = words_[at + 1U];
    at_ += 2U;
    on_target_(at);
    values(count);
  }

private:
  reloco::span<const std::uint32_t> words_;
  OnValue &on_value_;
  OnTarget &on_target_;
  std::size_t at_ = 0;
};

} // namespace detail

/**
 * @brief Goes through @p words, the operands of @p in: calls @p on_value with the place of each value, and @p on_target
 * with the place of each block, which the number of its arguments and then those follow.
 *
 * The operands must have the form that `opcode` gives, as those from a `builder` do.
 */
template <class OnValue, class OnTarget>
void visit_operand_places(reloco::span<const std::uint32_t> words, const instruction &in, OnValue &&on_value,
                          OnTarget &&on_target) noexcept {
  detail::operand_walker walk(words, on_value, on_target);
  switch (in.op) {
  case opcode::load:
  case opcode::store:
  case opcode::atomic_load:
  case opcode::atomic_store:
  case opcode::atomic_rmw:
  case opcode::atomic_cmpxchg:
    walk.skip(2);
    walk.values(pointer_operand(in.op) - 1U);
    if (in.flags.contains(attribute::has_slow)) {
      walk.values(1);
      walk.target();
    }
    return;
  case opcode::detour:
    walk.values(2);
    walk.target();
    return;
  case opcode::guard:
    walk.values(1);
    walk.target();
    return;
  case opcode::br:
    walk.target();
    return;
  case opcode::br_if:
    walk.values(1);
    walk.target();
    walk.target();
    return;
  case opcode::switch_:
    walk.values(1);
    walk.target();
    while (!walk.at_end()) {
      walk.skip(2);
      walk.target();
    }
    return;
  case opcode::source:
  case opcode::stack_slot:
    return;
  case opcode::call:
  case opcode::call_indirect:
  case opcode::tail_call:
  case opcode::tail_call_indirect:
    walk.skip(1);
    walk.rest();
    return;
  default:
    walk.rest();
    return;
  }
}

/** @brief The number of the case of a `switch_` whose target is the operand @p at. */
[[nodiscard]] constexpr std::uint64_t case_number(reloco::span<const std::uint32_t> words, std::size_t at) noexcept {
  return words[at - 2U] | static_cast<std::uint64_t>(words[at - 1U]) << 32U;
}

namespace detail {
[[nodiscard]] constexpr bool same_types(reloco::span<const type> a, reloco::span<const type> b) noexcept {
  bool same = a.size() == b.size();
  for (std::size_t i = 0; same && i < a.size(); ++i) {
    same = a[i] == b[i];
  }
  return same;
}
} // namespace detail

/** @brief Where the target after the one at the operand @p at of a `switch_` is; the first, at 1, is the default. */
[[nodiscard]] constexpr std::size_t next_case(reloco::span<const std::uint32_t> words, std::size_t at) noexcept {
  const std::size_t left = words.size() - at;
  const std::size_t passed = words[at + 1U];
  return left > 4U && passed < left - 4U ? at + 4U + passed : words.size();
}

/** @brief Calls @p on_value with each value that @p in uses, and @p on_target with each block it may go to and the
 * number of arguments passed. */
template <class OnValue, class OnTarget>
void visit_operands(const function &f, const instruction &in, OnValue &&on_value, OnTarget &&on_target) noexcept {
  const reloco::span<const std::uint32_t> words = f.operands(in);
  visit_operand_places(
      words, in, [&](std::size_t at) { on_value(value{words[at]}); },
      [&](std::size_t at) { on_target(block{words[at]}, words[at + 1U]); });
}

#if MICROJIT_SHARED_PROVIDE_DEFINITIONS
#include "module.ipp"
#endif

} // namespace microjit::ir
