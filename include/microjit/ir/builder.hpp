// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file builder.hpp
 * @brief Builds functions from C++ (docs/ir-design.md, section 9).
 *
 * @code
 * ir::builder build(module, module.try_add_function("add3", {{i32, i32, i32}}, {{i32}}).value());
 * const value s = build.integer(int_op::add, build.parameter(0), build.parameter(1));
 * build.ret({s});
 * auto done = build.finish();   // the first thing that went wrong, if anything did
 * @endcode
 */

#include <microjit/detail/compat.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/verifier.hpp>

#include <reloco/error.hpp>
#include <reloco/expected.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/optional.hpp>
#include <reloco/span.hpp>

#include <cstdint>
#include <initializer_list>

namespace microjit::ir {

/** @brief The values passed to a block, a call or a return: `{a, b}` or a span. */
class RELOCO_POINTER value_list {
public:
  constexpr value_list() noexcept = default;
  // NOLINTNEXTLINE(google-explicit-constructor): a parameter type, for braces at the call
  constexpr value_list(std::initializer_list<value> values RELOCO_LIFETIMEBOUND) noexcept {
    RELOCO_UNSAFE("begin and size of an initializer_list describe its array") {
      values_ = reloco::span<const value>(values.begin(), values.size());
    }
  }
  // NOLINTNEXTLINE(google-explicit-constructor)
  constexpr value_list(reloco::span<const value> values RELOCO_LIFETIMEBOUND) noexcept : values_(values) {}

  [[nodiscard]] constexpr reloco::span<const value> get() const noexcept { return values_; }

private:
  reloco::span<const value> values_{};
};

/** @brief Where a memory access goes. */
struct address {
  region where{};
  value base{};
  std::int32_t offset = 0;
  attributes flags{};
};

/** @brief Two results. */
struct value_pair {
  value first{};
  value second{};
};

/**
 * @brief Appends to one function of a module, which must outlive it.
 *
 * Nothing here returns an error. The first problem, a mistake or a lack of memory, is remembered; from then on nothing
 * is appended and results are invalid handles, which may be passed on. `finish` tells.
 */
class RELOCO_POINTER builder {
public:
  builder(module &m RELOCO_LIFETIMEBOUND RELOCO_LIFETIME_CAPTURE_BY_THIS, symbol of) noexcept : m_(m) {
    if (of.index >= m.symbols_.size() || !has_body(m.symbols_[of.index].kind)) {
      fail(reloco::error::invalid_argument, "a builder needs a function of the module");
      return;
    }
    function_ = m.symbols_[of.index].body;
  }

  /** @brief A new block with its parameters. Slow blocks may also have a result. */
  [[nodiscard]] MICROJIT_API block add_block(block_kind kind = block_kind::normal,
                                             reloco::span<const type> parameters = {},
                                             reloco::span<const type> results = {}) noexcept;
  /** @brief Appends to @p b from now on. A new builder appends to the entry block. */
  MICROJIT_API void switch_to(block b) noexcept;

  [[nodiscard]] value parameter(std::uint32_t index) const noexcept { return parameter(block{0}, index); }
  /** @brief Parameter @p index of @p b; an invalid handle if there is none. */
  [[nodiscard]] MICROJIT_API value parameter(block b, std::uint32_t index) const noexcept;
  /** @brief A constant of an integer type, or a pointer or float by its bits. */
  [[nodiscard]] MICROJIT_API value constant(type t, std::uint64_t bits) noexcept;

  /**
   * @brief A variable, which `set` gives a value and `get` reads, in any block and in any order of the blocks.
   *
   * `get` gives the last value that was set on the way to where the builder appends now. `finish` adds parameters to
   * the blocks where different values meet, and passes them. Every way to a `get` has to go through a `set`.
   *
   * An exit or slow block has the values from where it is entered. What a slow block sets does not come back with
   * `resume`, other than its result and variables with a home.
   */
  [[nodiscard]] MICROJIT_API variable declare(type t) noexcept;
  /**
   * @brief A variable that is a place in memory: `get` is like a load from @p at, and `set` like a store there.
   *
   * Only, it is kept in a value for as long as nothing can see the difference. It is loaded when it is needed, and
   * stored, if it has been set, where the function ends and before anything that may read or write it: a call whose
   * effects include its region, or a load or store there that may touch it. So it has its value also when an exit
   * block returns, and a slow block may set it.
   *
   * The region has to be private. The base of @p at is an argument of the function or a constant, and the same for all
   * homes in one region, none of which may overlap. There can be 256.
   */
  [[nodiscard]] MICROJIT_API variable declare_home(type t, const address &at) noexcept;
  MICROJIT_API void set(variable v, value to) noexcept;
  [[nodiscard]] MICROJIT_API value get(variable v) noexcept;

  [[nodiscard]] value integer(int_op op, value a, value b) noexcept {
    return one(opcode::integer, type_of(a), static_cast<std::uint8_t>(op), {a, b}, type_of(a));
  }
  [[nodiscard]] value unary(int_unary_op op, value a) noexcept {
    return one(opcode::unary, type_of(a), static_cast<std::uint8_t>(op), {a}, type_of(a));
  }
  [[nodiscard]] value icmp(int_cond cond, value a, value b) noexcept {
    return one(opcode::icmp, type_of(a), static_cast<std::uint8_t>(cond), {a, b}, type::i1);
  }
  [[nodiscard]] value_pair overflow(overflow_op op, value a, value b) noexcept {
    return two(opcode::overflow, static_cast<std::uint8_t>(op), {a, b}, type_of(a));
  }
  [[nodiscard]] value_pair add_carry(value a, value b, value carry) noexcept {
    return two(opcode::add_carry, 0, {a, b, carry}, type_of(a));
  }
  [[nodiscard]] value_pair sub_borrow(value a, value b, value borrow) noexcept {
    return two(opcode::sub_borrow, 0, {a, b, borrow}, type_of(a));
  }
  [[nodiscard]] value select(value condition, value a, value b) noexcept {
    return one(opcode::select, type_of(a), 0, {condition, a, b}, type_of(a));
  }
  [[nodiscard]] value zext(type to, value a) noexcept { return one(opcode::zext, to, 0, {a}, to); }
  [[nodiscard]] value sext(type to, value a) noexcept { return one(opcode::sext, to, 0, {a}, to); }
  [[nodiscard]] value trunc(type to, value a) noexcept { return one(opcode::trunc, to, 0, {a}, to); }
  [[nodiscard]] value ptradd(value pointer, value index) noexcept {
    return one(opcode::ptradd, type_of(index), 0, {pointer, index}, type::ptr);
  }
  [[nodiscard]] value ptradd_s(value pointer, value index) noexcept {
    return one(opcode::ptradd_s, type_of(index), 0, {pointer, index}, type::ptr);
  }

  /** @brief The address as a number: cut to @p to, or zero-extended. */
  [[nodiscard]] value ptrtoint(type to, value pointer) noexcept { return one(opcode::ptrtoint, to, 0, {pointer}, to); }
  /** @brief A number of any integer type as an address: cut to its size, or zero-extended. */
  [[nodiscard]] value inttoptr(value a) noexcept { return one(opcode::inttoptr, type_of(a), 0, {a}, type::ptr); }
  /**
   * @brief The address of @p size bytes in the frame of the function, which are there until it returns or makes a tail
   * call. Belongs in the entry block. What they contain at first is not defined.
   *
   * @p alignment is a power of 2, up to 16; on Cortex-M up to 8.
   */
  [[nodiscard]] MICROJIT_API value stack_slot(std::uint32_t size, std::uint32_t alignment) noexcept;

  [[nodiscard]] MICROJIT_API value load(type t, const address &from) noexcept;
  /** @brief A load if @p condition holds; otherwise @p slow is entered and gives the value. */
  [[nodiscard]] MICROJIT_API value load(type t, const address &from, value condition, block slow,
                                        value_list arguments) noexcept;
  MICROJIT_API void store(value stored, const address &to) noexcept;
  MICROJIT_API void store(value stored, const address &to, value condition, block slow, value_list arguments) noexcept;

  /**
   * @brief Atomic accesses, of integers from `i8` on and pointers. Other threads see each at once or not at all.
   *
   * The address has to be a multiple of the size. The memory has the machine's byte order, and there are no attributes.
   * As with other accesses, @p slow is entered instead if a @p condition is given that does not hold.
   */
  [[nodiscard]] MICROJIT_API value atomic_load(type t, const address &from, memory_order order) noexcept;
  [[nodiscard]] MICROJIT_API value atomic_load(type t, const address &from, memory_order order, value condition,
                                               block slow, value_list arguments) noexcept;
  MICROJIT_API void atomic_store(value stored, const address &to, memory_order order) noexcept;
  MICROJIT_API void atomic_store(value stored, const address &to, memory_order order, value condition, block slow,
                                 value_list arguments) noexcept;
  /** @brief Changes the memory by @p op and @p with, and gives what was there before. A pointer has only `xchg`. */
  // NOLINTNEXTLINE(modernize-use-nodiscard): it may be wanted for its effect
  MICROJIT_API value atomic_rmw(atomic_op op, value with, const address &at, memory_order order) noexcept;
  // NOLINTNEXTLINE(modernize-use-nodiscard): the same
  MICROJIT_API value atomic_rmw(atomic_op op, value with, const address &at, memory_order order, value condition,
                                block slow, value_list arguments) noexcept;
  /**
   * @brief Stores @p wanted if @p expected is there. Gives what was there, and whether it was stored.
   *
   * It does not fail for another reason. If it fails, it only loads: then @p order means what it does for a load.
   */
  // NOLINTNEXTLINE(modernize-use-nodiscard): the same
  MICROJIT_API value_pair atomic_cmpxchg(value expected, value wanted, const address &at, memory_order order) noexcept;
  // NOLINTNEXTLINE(modernize-use-nodiscard): the same
  MICROJIT_API value_pair atomic_cmpxchg(value expected, value wanted, const address &at, memory_order order,
                                         value condition, block slow, value_list arguments) noexcept;
  MICROJIT_API void fence(memory_order order) noexcept;

  /** @brief @p fast if @p condition holds, else what @p slow gives. */
  [[nodiscard]] MICROJIT_API value detour(value condition, value fast, block slow, value_list arguments) noexcept;

  /** @brief A call; its results are consecutive values, of which this is the first. */
  // NOLINTNEXTLINE(modernize-use-nodiscard): a call may be wanted for its effects
  MICROJIT_API value call(symbol callee, value_list arguments) noexcept;
  /**
   * @brief Calls whatever is at @p address, in the way that @p like is called: with its signature, convention and
   * effects.
   *
   * @p like is an external for functions of the platform's C calling convention, and else an internal function. An
   * external that is only used for this needs no address when the code is placed.
   */
  // NOLINTNEXTLINE(modernize-use-nodiscard): the same
  MICROJIT_API value call_indirect(symbol like, value address, value_list arguments) noexcept;
  /** @brief Result @p index of the call that gave @p first. */
  [[nodiscard]] static constexpr value result(value first, std::uint32_t index) noexcept {
    return first.valid() ? value{first.index + index} : first;
  }

  /** @brief Goes on if @p condition holds, else leaves to the exit block @p leave. */
  MICROJIT_API void guard(value condition, block leave, value_list arguments) noexcept;
  MICROJIT_API void source(std::uint32_t position) noexcept;

  MICROJIT_API void br(block to, value_list arguments = {}) noexcept;
  MICROJIT_API void br_if(value condition, block then, value_list then_arguments, block otherwise,
                          value_list otherwise_arguments) noexcept;
  /**
   * @brief Goes where @p v says: to the case with its number, or else to @p otherwise.
   *
   * `add_case` follows for each case, and then `end_switch`. The numbers have to ascend, as unsigned ones of the type
   * of @p v; for a signed type, those of negative numbers come last.
   */
  MICROJIT_API void begin_switch(value v, block otherwise, value_list arguments = {}) noexcept;
  MICROJIT_API void add_case(std::uint64_t number, block to, value_list arguments = {}) noexcept;
  MICROJIT_API void end_switch() noexcept;
  MICROJIT_API void ret(value_list values = {}) noexcept;
  MICROJIT_API void tail_call(symbol callee, value_list arguments) noexcept;
  /** @brief The same, to @p address, where there is a function like the internal @p like. */
  MICROJIT_API void tail_call_indirect(symbol like, value address, value_list arguments) noexcept;
  MICROJIT_API void resume(value_list values = {}) noexcept;
  MICROJIT_API void trap() noexcept;

  /**
   * @brief The first problem while building or, if there was none, the first one that `verify` finds.
   *
   * If there are variables, they are gone after it, and values from before, also parameters, may have other numbers.
   */
  [[nodiscard]] MICROJIT_API reloco::expected<void, problem> finish() noexcept;

  /** @brief Nothing has gone wrong yet. */
  [[nodiscard]] bool ok() const noexcept { return !failed_; }
  /** @brief What went wrong first, if anything did. */
  [[nodiscard]] problem first_problem() const noexcept { return problem_; }
  /** @brief The block that is appended to. */
  [[nodiscard]] block current() const noexcept { return block{current_}; }
  [[nodiscard]] const module &owner() const noexcept RELOCO_LIFETIMEBOUND { return m_; }
  /** @brief The function being built. */
  [[nodiscard]] const function &built() const noexcept RELOCO_LIFETIMEBOUND { return body(); }
  /** @brief The type of @p v; `i32` if it is invalid. */
  [[nodiscard]] MICROJIT_API type type_of(value v) const noexcept;

private:
  /** @brief What is wrong with the home @p at of a variable of type @p t; null if nothing is. */
  [[nodiscard]] MICROJIT_API const char *RELOCO_STATIC_STR check_home(type t, const address &at) const noexcept;
  /** @brief Remembers that a home may be another after @p in, which has just been appended. */
  [[nodiscard]] MICROJIT_API reloco::result<void> try_note_effect(const instruction &in) noexcept;
  /** @brief The cell of @p v in the current block; none, with a problem, if it cannot be used there. */
  [[nodiscard]] MICROJIT_API reloco::optional<std::uint32_t> cell_here(variable v) noexcept;
  [[nodiscard]] bool has_ended() const noexcept {
    const std::uint32_t last = body().blocks_[current_].last;
    return last != handle<void>::none && is_terminator(body().instructions_[last].op);
  }
  MICROJIT_API void fail(reloco::error code, const char *RELOCO_STATIC_STR message) noexcept;
  // An instruction is made by starting it, adding its operands and results, and ending it.
  [[nodiscard]] MICROJIT_API value call_with(opcode op, symbol callee, value address, value_list arguments) noexcept;
  [[nodiscard]] MICROJIT_API instruction start(opcode op, type t, std::uint8_t sub = 0, attributes flags = {}) noexcept;
  MICROJIT_API void word(std::uint32_t w) noexcept;
  MICROJIT_API void words(value_list values) noexcept;
  MICROJIT_API void target(block b, value_list arguments) noexcept;
  /** @brief Adds a result. All operands come before the first. */
  MICROJIT_API void gives(type t) noexcept;
  MICROJIT_API value end(instruction in) noexcept;

  /** @brief Starts an atomic access and adds its operands up to the pointer. */
  [[nodiscard]] MICROJIT_API instruction start_atomic(opcode op, type t, std::uint8_t sub, value_list values,
                                                      const address &at, attributes slow) noexcept;
  [[nodiscard]] MICROJIT_API value one(opcode op, type t, std::uint8_t sub, value_list values, type result) noexcept;
  [[nodiscard]] MICROJIT_API value_pair two(opcode op, std::uint8_t sub, value_list values, type t) noexcept;
  [[nodiscard]] function &body() noexcept RELOCO_LIFETIMEBOUND { return m_.functions_[function_]; }
  [[nodiscard]] const function &body() const noexcept RELOCO_LIFETIMEBOUND { return m_.functions_[function_]; }

  module &m_;
  std::uint32_t function_ = 0;
  std::uint32_t current_ = 0;
  bool in_switch_ = false; ///< `switch_` is not in its block yet.
  bool failed_ = false;
  instruction switch_{};
  problem problem_{};
};

#if MICROJIT_SHARED_PROVIDE_DEFINITIONS
#include "builder_variables.ipp"
// Uses the one above.
#include "builder.ipp"
#endif

} // namespace microjit::ir
