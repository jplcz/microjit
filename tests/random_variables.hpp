// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file random_variables.hpp
 * @brief Random programs whose blocks only use the variables of a builder. They can be built, in a random order, and
 * run directly, on variables that are just that.
 *
 * In most, some variables have a home in the region `@own`, which is all of the `memory_size` bytes that the first
 * argument leads to. Loads, stores and the externals of `program_externals.hpp` use them there.
 */

#include "program_externals.hpp"
#include "program_runner.hpp"

#include <microjit/ir/builder.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/profile.hpp>

#include <reloco/default_allocator.hpp>
#include <reloco/span.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace microjit_test {

namespace ir = microjit::ir;

/// `@f(ptr, i64, i64, i64) -> i64`, which always returns.
class variable_program {
public:
  using numbers = std::vector<std::uint64_t>;
  static constexpr std::size_t argument_count = 3;

  explicit variable_program(std::uint32_t seed) : random_(seed) {
    const std::uint32_t variables = 3U + below(6);
    for (std::uint32_t v = 0; v < variables; ++v) {
      const std::vector<ir::type> all = {ir::type::i8, ir::type::i32, ir::type::i64, ir::type::i32};
      types_.push_back(all.at(v < all.size() ? v : below(4)));
      has_home_.push_back(seed % 4U != 0U && below(3) != 0U);
      is_in_memory_.push_back(has_home_.at(v) && below(2) == 0U);
    }
    uses_memory_ = seed % 4U != 0U;
    normal_ = 1U + below(9);
    exits_ = 1U + below(3);
    slow_ = 1U + below(3);
    for (std::uint32_t b = 0; b < normal_ + exits_ + slow_; ++b) {
      const block made = make_block(b);
      blocks_.push_back(made);
    }
  }

  /// Adding the function, which `build` relies on, does not fail for a lack of memory.
  static bool has_room(ir::module &m) {
    const std::vector<ir::type> wide(argument_count, ir::type::i64);
    return m.try_add_function("room", wide, wide).has_value();
  }

  /// What is wrong with the function, or "fine".
  const char *RELOCO_STATIC_STR build(ir::module &m, std::uint32_t seed) const {
    const std::vector<ir::type> parameters{ir::type::ptr, ir::type::i64, ir::type::i64, ir::type::i64};
    const std::vector<ir::type> one{ir::type::i64};
    if (!add_externals(m)) {
      return "out of memory";
    }
    const auto added = m.try_add_function("f", parameters, one, ir::symbol_kind::host);
    if (!added) {
      return "out of memory";
    }
    const ir::symbol self = added.value();
    ir::builder build(m, self);
    std::vector<ir::variable> variables;
    for (std::uint32_t v = 0; v < types_.size(); ++v) {
      const ir::address at{own, build.parameter(0), offset_of(v), attributes_of(v)};
      variables.push_back(has_home_.at(v) ? build.declare_home(types_.at(v), at) : build.declare(types_.at(v)));
    }
    const ir::variable fuel = build.declare(ir::type::i32);
    for (std::uint32_t v = 0; v < types_.size(); ++v) {
      if (is_in_memory_.at(v)) {
        continue;
      }
      const ir::value from = build.parameter(1U + v % std::uint32_t{argument_count});
      build.set(variables.at(v), types_.at(v) == ir::type::i64 ? from : build.trunc(types_.at(v), from));
    }
    const ir::value n1 = build.constant(ir::type::i32, most_blocks);
    build.set(fuel, n1);
    std::vector<ir::block> places;
    for (const block &each : blocks_) {
      const std::vector<ir::type> takes(each.has_parameter ? 1U : 0U, ir::type::i64);
      const std::vector<ir::type> results(each.kind == ir::block_kind::slow ? 1U : 0U, ir::type::i32);
      places.push_back(build.add_block(each.kind, takes, results));
    }
    pass(build, places, variables, 0);

    // The blocks grow a bit here and a bit there.
    std::mt19937 random(seed);
    std::vector<std::size_t> done(blocks_.size());
    std::vector<std::uint32_t> open;
    for (std::uint32_t b = 0; b < blocks_.size(); ++b) {
      open.push_back(b);
    }
    while (!open.empty()) {
      const std::size_t chosen = random() % open.size();
      const std::uint32_t b = open.at(chosen);
      const block &each = blocks_.at(b);
      build.switch_to(places.at(b));
      for (std::uint32_t left = 1U + static_cast<std::uint32_t>(random() % 6U);
           left > 0U && done.at(b) < each.steps.size(); --left) {
        if (done.at(b) == 0U) {
          start(build, places, variables, b, fuel);
        }
        append(build, places, variables, each.steps.at(done.at(b)));
        ++done.at(b);
      }
      if (done.at(b) == each.steps.size()) {
        open.at(chosen) = open.at(open.size() - 1U);
        open.resize(open.size() - 1U);
      }
    }
    const auto end = build.finish();
    return end ? "fine" : end.error().message;
  }

  /// The result, on real variables, and on @p bytes, which it changes.
  [[nodiscard]] std::uint64_t run(const numbers &arguments, memory &bytes) const {
    machine now{numbers(types_.size()), bytes};
    for (std::uint32_t v = 0; v < types_.size(); ++v) {
      if (!is_in_memory_.at(v)) {
        put(now, v, arguments.at(v % argument_count));
      }
    }
    std::uint32_t at = 0;
    std::uint32_t fuel = most_blocks;
    std::uint64_t passed = value(now, 2);
    while (true) {
      const block &each = blocks_.at(at);
      if (each.has_parameter) {
        put(now, 2, passed);
      }
      if (each.kind == ir::block_kind::normal) {
        if (fuel == 0U) {
          at = normal_;
          passed = value(now, 2);
          continue;
        }
        --fuel;
      }
      std::uint32_t next = none;
      for (const step &s : each.steps) {
        next = execute(now, s);
        if (next != none) {
          break;
        }
      }
      if (next == none) {
        const std::uint64_t result = mixed(now);
        bytes = now.bytes;
        return result;
      }
      passed = value(now, 2);
      at = next;
    }
  }

private:
  static constexpr std::uint32_t none = ~std::uint32_t{0};
  static constexpr std::uint32_t most_blocks = 40;
  static constexpr ir::region own{0};

  struct machine {
    numbers variables;
    memory bytes;
  };

  enum class what : std::uint8_t {
    set,
    copy,
    number,
    peek,
    look,
    touch,
    load,
    store,
    guard,
    detour,
    load_or_detour,
    jump,
    branch,
    choose,
    leave,
    resume
  };
  /// Variable 0 is an i8, 1 an i32 and 2 an i64, which is also what a block with a parameter is given.
  struct step {
    what does = what::set;
    ir::int_op op = ir::int_op::add;
    std::uint32_t to = 0;
    std::uint32_t a = 0;
    std::uint32_t b = 0;
    std::uint32_t number = 0; ///< Also an offset.
    bool by_other_pointer = false;
    std::vector<std::uint32_t> targets;
  };
  struct block {
    ir::block_kind kind = ir::block_kind::normal;
    bool has_parameter = false;
    std::vector<step> steps;
  };

  std::uint32_t below(std::uint32_t end) { return static_cast<std::uint32_t>(random_() % end); }
  std::uint32_t any() { return below(static_cast<std::uint32_t>(types_.size())); }
  std::uint32_t like(std::uint32_t v) {
    std::uint32_t found = any();
    while (types_.at(found) != types_.at(v)) {
      found = any();
    }
    return found;
  }

  block make_block(std::uint32_t b) {
    block made;
    made.kind = b < normal_            ? ir::block_kind::normal
                : b < normal_ + exits_ ? ir::block_kind::exit
                                       : ir::block_kind::slow;
    made.has_parameter = below(3) == 0U;
    for (std::uint32_t n = below(6); n > 0U; --n) {
      made.steps.push_back(make_step(made.kind));
    }
    step end;
    if (made.kind != ir::block_kind::normal) {
      end.does = made.kind == ir::block_kind::exit ? what::leave : what::resume;
    } else {
      const std::uint32_t kind = below(8);
      end.does = kind < 3U ? what::jump : kind < 6U ? what::branch : kind < 7U ? what::choose : what::leave;
      end.a = any();
      const std::uint32_t targets = end.does == what::jump ? 1U : end.does == what::branch ? 2U : 1U + below(5);
      for (std::uint32_t t = 0; t < targets; ++t) {
        end.targets.push_back(below(8) == 0U ? normal_ + below(exits_) : below(normal_));
      }
    }
    made.steps.push_back(end);
    return made;
  }

  step make_step(ir::block_kind kind) {
    step s;
    s.to = any();
    s.a = like(s.to);
    s.b = like(s.to);
    s.number = below(200);
    const std::vector<ir::int_op> all{ir::int_op::add, ir::int_op::xor_, ir::int_op::mul, ir::int_op::sub};
    s.op = all.at(below(4));
    const std::uint32_t chosen = below(10);
    s.does = chosen < 4U ? what::set : chosen < 6U ? what::copy : chosen < 7U ? what::number : what::set;
    if (uses_memory_ && below(3) == 0U) {
      const std::vector<what> uses{what::peek, what::look, what::touch, what::load, what::store};
      s.does = uses.at(below(5));
      s.number = static_cast<std::uint32_t>(offset_of(any())) + (below(3) == 0U ? below(8) : 0U);
      s.by_other_pointer = below(4) == 0U;
    } else if (chosen >= 8U && kind != ir::block_kind::exit) {
      s.does = chosen == 8U || kind == ir::block_kind::slow ? what::guard : what::detour;
      s.a = any();
      s.to = 1;
      if (s.does == what::detour && uses_memory_ && below(2) == 0U) {
        s.does = what::load_or_detour;
        s.number = static_cast<std::uint32_t>(offset_of(any()));
      }
      s.targets.push_back(s.does == what::guard ? normal_ + below(exits_) : normal_ + exits_ + below(slow_));
    }
    return s;
  }

  [[nodiscard]] std::uint64_t cut(std::uint32_t v, std::uint64_t n) const {
    const unsigned bits = ir::integer_bits(types_.at(v));
    return bits >= 64U ? n : n & ((std::uint64_t{1} << bits) - 1U);
  }
  [[nodiscard]] std::uint64_t mixed(const machine &now) const {
    std::uint64_t sum = 0;
    for (std::uint32_t v = 0; v < types_.size(); ++v) {
      sum = sum * 31U + value(now, v);
    }
    return sum;
  }

  /// The block to go to, or none.
  std::uint32_t execute(machine &now, const step &s) const {
    switch (s.does) {
    case what::set: {
      const std::uint64_t a = value(now, s.a);
      const std::uint64_t b = value(now, s.b);
      put(now, s.to,
          s.op == ir::int_op::add    ? a + b
          : s.op == ir::int_op::xor_ ? a ^ b
          : s.op == ir::int_op::mul  ? a * b
                                     : a - b);
      return none;
    }
    case what::copy:
      put(now, s.to, value(now, s.a));
      return none;
    case what::number:
      put(now, s.to, s.number);
      return none;
    case what::peek:
      put(now, 2, peek(now.bytes.data()));
      return none;
    case what::look:
      put(now, 2, look(now.bytes.data()));
      return none;
    case what::touch:
      put(now, 1, touch(now.bytes.data(), static_cast<std::uint32_t>(value(now, 1) & 63U)) ? 1U : 0U);
      return none;
    case what::load:
      put(now, s.to, read(now, s.to, s.number));
      return none;
    case what::store:
      write(now, s.a, s.number, value(now, s.a));
      return none;
    case what::guard:
      return holds(now, s) ? none : s.targets.at(0);
    case what::detour:
      return detour(now, s, value(now, s.to));
    case what::load_or_detour:
      return detour(now, s, holds(now, s) ? read(now, 1, s.number) : 0U);
    case what::jump:
      return s.targets.at(0);
    case what::branch:
      return s.targets.at(holds(now, s) ? 0 : 1);
    case what::choose: {
      const std::uint64_t n = value(now, 1) & 7U;
      return s.targets.at(n + 1U < s.targets.size() ? static_cast<std::size_t>(n) + 1U : 0U);
    }
    case what::leave:
    case what::resume:
      return none;
    }
    return none;
  }
  [[nodiscard]] bool holds(const machine &now, const step &s) const { return (value(now, s.a) & 3U) != 0U; }

  /// A slow block has its own variables, other than those with a home, and gives back variable 1. It may also leave.
  std::uint32_t detour(machine &now, const step &s, std::uint64_t fast) const {
    if (holds(now, s)) {
      put(now, s.to, fast);
      return none;
    }
    const numbers before = now.variables;
    for (const step &each : blocks_.at(s.targets.at(0)).steps) {
      const std::uint32_t next = execute(now, each);
      if (next != none) {
        return next;
      }
    }
    const std::uint64_t result = value(now, 1);
    now.variables = before;
    put(now, s.to, result);
    return none;
  }

  static bool add_externals(ir::module &m) {
    if (m.regions().empty() && !m.try_add_region("own", ir::region_kind::private_).has_value()) {
      return false;
    }
    const std::vector<ir::type> pointer{ir::type::ptr};
    const std::vector<ir::type> both{ir::type::ptr, ir::type::i32};
    const std::vector<ir::type> number{ir::type::i64};
    const std::vector<ir::type> flag{ir::type::i1};
    return m.try_add_external("peek", pointer, number, ir::effects{1, 0}).has_value() &&
           m.try_add_external("look", pointer, number, ir::effects{1, 1}).has_value() &&
           m.try_add_external("touch", both, flag, ir::effects{1, 1}).has_value();
  }
  [[nodiscard]] static std::int32_t offset_of(std::uint32_t v) {
    return static_cast<std::int32_t>(8U * v + (v % 2U == 0U ? 0U : 256U));
  }
  [[nodiscard]] static ir::attributes attributes_of(std::uint32_t v) {
    return v % 3U == 0U ? ir::attributes(ir::attribute::little) : ir::attribute::aligned | ir::attribute::little;
  }
  [[nodiscard]] std::uint64_t read(const machine &now, std::uint32_t like, std::uint32_t offset) const {
    std::uint64_t n = 0;
    for (std::uint32_t k = ir::integer_bits(types_.at(like)) / 8U; k-- > 0U;) {
      n = n << 8U | now.bytes.at(std::size_t{offset} + k);
    }
    return n;
  }
  void write(machine &now, std::uint32_t like, std::uint32_t offset, std::uint64_t n) const {
    for (std::uint32_t k = 0; k < ir::integer_bits(types_.at(like)) / 8U; ++k) {
      now.bytes.at(std::size_t{offset} + k) = static_cast<unsigned char>(n >> 8U * k);
    }
  }
  [[nodiscard]] std::uint64_t value(const machine &now, std::uint32_t v) const {
    return has_home_.at(v) ? read(now, v, static_cast<std::uint32_t>(offset_of(v))) : now.variables.at(v);
  }
  void put(machine &now, std::uint32_t v, std::uint64_t n) const {
    if (has_home_.at(v)) {
      write(now, v, static_cast<std::uint32_t>(offset_of(v)), n);
    } else {
      now.variables.at(v) = cut(v, n);
    }
  }

  static ir::value condition(ir::builder &build, const std::vector<ir::variable> &variables, const step &s) {
    const ir::value a = build.get(variables.at(s.a));
    const ir::type t = build.type_of(a);
    const ir::value three = build.constant(t, 3);
    const ir::value zero = build.constant(t, 0);
    const ir::value low = build.integer(ir::int_op::and_, a, three);
    return build.icmp(ir::int_cond::ne, low, zero);
  }
  [[nodiscard]] std::vector<ir::value> passed(ir::builder &build, const std::vector<ir::variable> &variables,
                                              std::uint32_t to) const {
    std::vector<ir::value> values;
    if (blocks_.at(to).has_parameter) {
      values.push_back(build.get(variables.at(2)));
    }
    return values;
  }
  void pass(ir::builder &build, const std::vector<ir::block> &places, const std::vector<ir::variable> &variables,
            std::uint32_t to) const {
    const std::vector<ir::value> values = passed(build, variables, to);
    build.br(places.at(to), {values});
  }

  /// A block takes its parameter, and stops if there have been too many before.
  void start(ir::builder &build, const std::vector<ir::block> &places, const std::vector<ir::variable> &variables,
             std::uint32_t b, ir::variable fuel) const {
    if (blocks_.at(b).has_parameter) {
      build.set(variables.at(2), build.parameter(places.at(b), 0));
    }
    if (blocks_.at(b).kind == ir::block_kind::normal) {
      const ir::value left = build.get(fuel);
      const ir::value zero = build.constant(ir::type::i32, 0);
      const ir::value goes_on = build.icmp(ir::int_cond::ne, left, zero);
      const std::vector<ir::value> values = passed(build, variables, normal_);
      build.guard(goes_on, places.at(normal_), {values});
      const ir::value one = build.constant(ir::type::i32, 1);
      const ir::value n1 = build.integer(ir::int_op::sub, left, one);
      build.set(fuel, n1);
    }
  }

  void append(ir::builder &build, const std::vector<ir::block> &places, const std::vector<ir::variable> &variables,
              const step &s) const {
    switch (s.does) {
    case what::set: {
      const ir::value a = build.get(variables.at(s.a));
      const ir::value b = build.get(variables.at(s.b));
      const ir::value n1 = build.integer(s.op, a, b);
      build.set(variables.at(s.to), n1);
      break;
    }
    case what::copy: {
      const ir::value n2 = build.get(variables.at(s.a));
      build.set(variables.at(s.to), n2);
      break;
    }
    case what::number: {
      const ir::value n3 = build.constant(types_.at(s.to), s.number);
      build.set(variables.at(s.to), n3);
      break;
    }
    case what::peek:
    case what::look: {
      const ir::symbol callee = build.owner().find(s.does == what::peek ? "peek" : "look").value();
      const ir::value seen = build.call(callee, {build.parameter(0)});
      build.set(variables.at(2), seen);
      break;
    }
    case what::touch: {
      const ir::symbol callee = build.owner().find("touch").value();
      const ir::value n = build.get(variables.at(1));
      const ir::value most = build.constant(ir::type::i32, 63);
      const ir::value low = build.integer(ir::int_op::and_, n, most);
      const ir::value odd = build.call(callee, {build.parameter(0), low});
      const ir::value wide = build.zext(ir::type::i32, odd);
      build.set(variables.at(1), wide);
      break;
    }
    case what::load: {
      const ir::address from = place(build, s);
      const ir::value loaded = build.load(types_.at(s.to), from);
      build.set(variables.at(s.to), loaded);
      break;
    }
    case what::store: {
      const ir::address to = place(build, s);
      const ir::value stored = build.get(variables.at(s.a));
      build.store(stored, to);
      break;
    }
    case what::load_or_detour: {
      const ir::value fast = condition(build, variables, s);
      const std::vector<ir::value> values = passed(build, variables, s.targets.at(0));
      const ir::address from = place(build, s);
      const ir::value loaded = build.load(ir::type::i32, from, fast, places.at(s.targets.at(0)), {values});
      build.set(variables.at(s.to), loaded);
      break;
    }
    case what::guard: {
      const ir::value goes_on = condition(build, variables, s);
      const std::vector<ir::value> values = passed(build, variables, s.targets.at(0));
      build.guard(goes_on, places.at(s.targets.at(0)), {values});
      break;
    }
    case what::detour: {
      const ir::value fast = condition(build, variables, s);
      const std::vector<ir::value> values = passed(build, variables, s.targets.at(0));
      const ir::value before = build.get(variables.at(s.to));
      const ir::value n4 = build.detour(fast, before, places.at(s.targets.at(0)), {values});
      build.set(variables.at(s.to), n4);
      break;
    }
    case what::jump:
      pass(build, places, variables, s.targets.at(0));
      break;
    case what::branch: {
      const ir::value holds = condition(build, variables, s);
      const std::vector<ir::value> first = passed(build, variables, s.targets.at(0));
      const std::vector<ir::value> second = passed(build, variables, s.targets.at(1));
      build.br_if(holds, places.at(s.targets.at(0)), {first}, places.at(s.targets.at(1)), {second});
      break;
    }
    case what::choose:
      append_switch(build, places, variables, s);
      break;
    case what::leave: {
      ir::value sum = build.constant(ir::type::i64, 0);
      const ir::value factor = build.constant(ir::type::i64, 31);
      for (std::uint32_t v = 0; v < types_.size(); ++v) {
        const ir::value n = build.get(variables.at(v));
        const ir::value wide = types_.at(v) == ir::type::i64 ? n : build.zext(ir::type::i64, n);
        const ir::value product = build.integer(ir::int_op::mul, sum, factor);
        sum = build.integer(ir::int_op::add, product, wide);
      }
      build.ret({sum});
      break;
    }
    case what::resume: {
      const ir::value result = build.get(variables.at(1));
      build.resume({result});
      break;
    }
    }
  }

  static ir::address place(ir::builder &build, const step &s) {
    const auto offset = static_cast<std::int32_t>(s.number);
    if (!s.by_other_pointer) {
      return {own, build.parameter(0), offset, ir::attribute::little};
    }
    const ir::value index = build.constant(ir::type::i32, 8);
    const ir::value pointer = build.ptradd(build.parameter(0), index);
    return {own, pointer, offset - 8, ir::attribute::little};
  }

  void append_switch(ir::builder &build, const std::vector<ir::block> &places,
                     const std::vector<ir::variable> &variables, const step &s) const {
    const ir::value n = build.get(variables.at(1));
    const ir::value seven = build.constant(ir::type::i32, 7);
    const ir::value low = build.integer(ir::int_op::and_, n, seven);
    const std::vector<ir::value> first = passed(build, variables, s.targets.at(0));
    build.begin_switch(low, places.at(s.targets.at(0)), {first});
    for (std::size_t k = 1; k < s.targets.size(); ++k) {
      const std::vector<ir::value> values = passed(build, variables, s.targets.at(k));
      build.add_case(k - 1U, places.at(s.targets.at(k)), {values});
    }
    build.end_switch();
  }

  std::mt19937 random_;
  std::vector<ir::type> types_;
  std::vector<bool> has_home_;
  std::vector<bool> is_in_memory_; ///< What a home has at first counts.
  bool uses_memory_ = false;
  std::uint32_t normal_ = 0;
  std::uint32_t exits_ = 0;
  std::uint32_t slow_ = 0;
  std::vector<block> blocks_; ///< Normal ones, then exits, then slow ones.
};

} // namespace microjit_test
