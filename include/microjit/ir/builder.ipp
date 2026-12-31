// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file builder.ipp
 * @brief Out-of-line bodies for `builder.hpp`, which includes this inside `namespace microjit::ir`.
 */

MICROJIT_API void builder::fail(reloco::error code, const char *RELOCO_STATIC_STR message) noexcept {
  if (!failed_) {
    failed_ = true;
    problem_ = problem{code, message, current_, handle<void>::none};
  }
}

MICROJIT_API type builder::type_of(value v) const noexcept {
  return !failed_ && v.index < body().values_.size() ? body().values_[v.index].of : type::i32;
}

MICROJIT_API block builder::add_block(block_kind kind, reloco::span<const type> parameters,
                                      reloco::span<const type> results) noexcept {
  if (failed_) {
    return {};
  }
  if (results.size() > (kind == block_kind::slow ? 2U : 0U)) {
    fail(reloco::error::invalid_argument, "only a slow block has results, at most two");
    return {};
  }
  const reloco::result<signature> shape = m_.try_add_signature(parameters, results);
  if (!shape) {
    fail(shape.error(), "the parameters of a block could not be added; is a type not in the profile?");
    return {};
  }
  const reloco::result<block> added = m_.try_add_block(function_, kind, shape.value());
  if (!added) {
    fail(added.error(), "too many blocks, or out of memory");
    return {};
  }
  return added.value();
}

MICROJIT_API void builder::switch_to(block b) noexcept {
  if (failed_) {
    return;
  }
  if (b.index >= body().blocks_.size()) {
    fail(reloco::error::invalid_argument, "not a block of this function");
    return;
  }
  current_ = b.index;
}

MICROJIT_API value builder::parameter(block b, std::uint32_t index) const noexcept {
  if (failed_ || b.index >= body().blocks_.size()) {
    return {};
  }
  const block_info &info = body().blocks_[b.index];
  return index < info.shape.parameter_count ? value{info.first_parameter + index} : value{};
}

MICROJIT_API value builder::constant(type t, std::uint64_t bits) noexcept {
  if (failed_) {
    return {};
  }
  if (!m_.groups_.contains(required_group(t))) {
    fail(reloco::error::invalid_argument, "the type is not in the module's profile");
    return {};
  }
  if (body().values_.size() / 8U >= m_.most_.instructions) {
    fail(reloco::error::invalid_argument, "the function is too large");
    return {};
  }
  if (is_integer(t)) {
    bits = eval_zext(t, t, bits);
  } else if (t == type::f32) {
    bits = eval_zext(type::i32, type::i32, bits);
  }
  const reloco::result<value> added = body().try_add_constant(t, bits);
  if (!added) {
    fail(added.error(), "out of memory");
    return {};
  }
  return added.value();
}

MICROJIT_API variable builder::declare(type t) noexcept {
  if (failed_) {
    return {};
  }
  if (!m_.groups_.contains(required_group(t))) {
    fail(reloco::error::invalid_argument, "the type is not in the module's profile");
    return {};
  }
  const auto index = static_cast<std::uint32_t>(body().variables_.types.size());
  if (index >= m_.most_.instructions) {
    fail(reloco::error::invalid_argument, "the function is too large");
    return {};
  }
  const reloco::result<void> listed = body().variables_.home_of.try_push_back(handle<void>::none);
  const reloco::result<void> added = listed ? body().variables_.types.try_push_back(t) : listed;
  if (!added) {
    fail(added.error(), "out of memory");
    return {};
  }
  return variable{index};
}

MICROJIT_API const char *RELOCO_STATIC_STR builder::check_home(type t, const address &at) const noexcept {
  constexpr std::size_t most_homes = 256; // as `home_set` has
  if (at.where.index >= m_.regions_.size() || m_.regions_[at.where.index].kind != region_kind::private_) {
    return "a home needs a private region of this module";
  }
  if (t == type::i1) {
    return "i1 cannot be loaded or stored";
  }
  if (at.flags.contains(attribute::little | attribute::big)) {
    return "an access has one byte order";
  }
  if (at.flags.intersects(attribute::volatile_ | attribute::has_slow)) {
    return "a home is not volatile";
  }
  if (at.base.index >= body().values_.size() || type_of(at.base) != type::ptr) {
    return "the base of a home is a pointer";
  }
  const value_info base = body().values_[at.base.index];
  if (base.kind != value_kind::constant && (base.kind != value_kind::parameter || base.definition != 0U)) {
    return "the base of a home is an argument of the function or a constant";
  }
  if (body().variables_.homes.size() >= most_homes) {
    return "too many variables with a home";
  }
  const detail::cell wanted{at.where.index, at.base.index, at.offset, t, {}};
  for (const detail::variable_home &each : body().variables_.homes) {
    if (detail::may_touch(each.at, wanted)) {
      return "two homes overlap, or are in one region with different bases";
    }
  }
  return nullptr;
}

MICROJIT_API variable builder::declare_home(type t, const address &at) noexcept {
  if (failed_) {
    return {};
  }
  const char *RELOCO_STATIC_STR wrong = check_home(t, at);
  if (wrong != nullptr) {
    fail(reloco::error::invalid_argument, wrong);
    return {};
  }
  const variable added = declare(t);
  if (failed_) {
    return {};
  }
  const detail::cell place{at.where.index, at.base.index, at.offset, t,
                           at.flags & (attribute::little | attribute::big)};
  body().variables_.home_of[added.index] = static_cast<std::uint32_t>(body().variables_.homes.size());
  const reloco::result<void> listed =
      body().variables_.homes.try_push_back(detail::variable_home{place, at.flags, added.index});
  if (!listed) {
    fail(listed.error(), "out of memory");
    return {};
  }
  return added;
}

MICROJIT_API reloco::result<void> builder::try_note_effect(const instruction &in) noexcept {
  const bool other =
      in.op == opcode::detour || in.op == opcode::store || is_atomic(in.op) || in.flags.contains(attribute::has_slow);
  if (body().variables_.homes.empty() || !(is_call(in.op) || other)) {
    return {};
  }
  if (body().variables_.last_effect.size() < body().blocks_.size()) {
    RELOCO_RETURN_IF_ERROR(body().variables_.last_effect.try_resize(body().blocks_.size(), 0U));
  }
  body().variables_.last_effect[in.parent] = static_cast<std::uint32_t>(body().instructions_.size());
  return {};
}

MICROJIT_API reloco::optional<std::uint32_t> builder::cell_here(variable v) noexcept {
  if (failed_) {
    return reloco::nullopt;
  }
  if (v.index >= body().variables_.types.size()) {
    fail(reloco::error::invalid_argument, "not a variable of this function");
  } else if (has_ended()) {
    fail(reloco::error::invalid_argument, "the block has ended already");
  } else if (detail::variable_resolver::is_too_large(m_, body())) {
    fail(reloco::error::invalid_argument, "the function is too large");
  } else {
    const reloco::result<std::uint32_t> cell = body().variables_.try_cell(current_, v.index);
    if (cell) {
      return cell.value();
    }
    fail(cell.error(), "out of memory");
  }
  return reloco::nullopt;
}

MICROJIT_API void builder::set(variable v, value to) noexcept {
  const reloco::optional<std::uint32_t> cell = cell_here(v);
  if (!cell) {
    return;
  }
  if (to.index >= body().values_.size()) {
    fail(reloco::error::invalid_argument, "an operand is not a value of this function");
    return;
  }
  if (type_of(to) != body().variables_.types[v.index]) {
    fail(reloco::error::invalid_argument, "a variable is set to a value of another type");
    return;
  }
  const auto at = static_cast<std::uint32_t>(body().instructions_.size());
  const reloco::result<void> added =
      body().variables_.sets.try_push_back(detail::variable_set{cell.value(), at, to.index, false});
  if (!added) {
    fail(added.error(), "out of memory");
    return;
  }
  body().variables_.cells[cell.value()].latest = to.index;
  body().variables_.cells[cell.value()].latest_at = at;
}

MICROJIT_API value builder::get(variable v) noexcept {
  const reloco::optional<std::uint32_t> cell = cell_here(v);
  if (!cell) {
    return {};
  }
  const detail::variable_cell known = body().variables_.cells[cell.value()];
  const bool has_home = body().variables_.home_of[v.index] != handle<void>::none;
  const std::uint32_t changed =
      has_home && current_ < body().variables_.last_effect.size() ? body().variables_.last_effect[current_] : 0U;
  if (known.latest != handle<void>::none && known.latest_at >= changed) {
    return value{known.latest};
  }
  const auto at = static_cast<std::uint32_t>(body().instructions_.size());
  const auto stands = static_cast<std::uint32_t>(body().values_.size());
  reloco::result<void> added = body().try_add_value(value_kind::parameter, body().variables_.types[v.index], current_);
  if (added && has_home) {
    added = body().variables_.sets.try_push_back(detail::variable_set{cell.value(), at, stands, true});
  }
  if (!added) {
    fail(added.error(), "out of memory");
    return {};
  }
  body().variables_.cells[cell.value()].latest = stands;
  body().variables_.cells[cell.value()].latest_at = at;
  if (!has_home) {
    body().variables_.cells[cell.value()].entered = stands;
    body().variables_.cells[cell.value()].read_in = current_;
  }
  return value{stands};
}

MICROJIT_API instruction builder::start(opcode op, type t, std::uint8_t sub, attributes flags) noexcept {
  instruction in;
  in.op = op;
  in.of = t;
  in.sub = sub;
  in.flags = flags;
  in.parent = current_;
  if (failed_) {
    return in;
  }
  in.first_operand = static_cast<std::uint32_t>(body().operands_.size());
  in.first_result = static_cast<std::uint32_t>(body().values_.size());
  if (in_switch_) {
    fail(reloco::error::invalid_argument, "a switch has not been ended");
  } else if (has_ended()) {
    fail(reloco::error::invalid_argument, "the block has ended already");
  } else if (body().instructions_.size() >= m_.most_.instructions || in.first_operand >= (1U << 30U)) {
    fail(reloco::error::invalid_argument, "the function is too large");
  }
  return in;
}

MICROJIT_API void builder::word(std::uint32_t w) noexcept {
  if (failed_) {
    return;
  }
  const reloco::result<void> added = body().try_add_operand(w);
  if (!added) {
    fail(added.error(), "out of memory");
  }
}

MICROJIT_API void builder::words(value_list values) noexcept {
  for (const value v : values.get()) {
    word(v.index);
  }
}

MICROJIT_API void builder::target(block b, value_list arguments) noexcept {
  word(b.index);
  word(static_cast<std::uint32_t>(arguments.get().size()));
  words(arguments);
}

MICROJIT_API void builder::gives(type t) noexcept {
  if (failed_) {
    return;
  }
  const auto index = static_cast<std::uint32_t>(body().instructions_.size());
  const reloco::result<void> added = body().try_add_value(value_kind::result, t, index);
  if (!added) {
    fail(added.error(), "out of memory");
  }
}

MICROJIT_API value builder::end(instruction in) noexcept {
  if (failed_) {
    return {};
  }
  const std::size_t operand_count = body().operands_.size() - in.first_operand;
  if (operand_count > 0xFFFFU) {
    fail(reloco::error::invalid_argument, "too many operands");
    return {};
  }
  in.operand_count = static_cast<std::uint16_t>(operand_count);
  in.result_count = static_cast<std::uint16_t>(body().values_.size() - in.first_result);
  const char *RELOCO_STATIC_STR wrong = check_instruction(m_, body(), in);
  if (wrong != nullptr) {
    fail(reloco::error::invalid_argument, wrong);
    return {};
  }
  reloco::result<void> added = body().try_append(in);
  if (added) {
    added = try_note_effect(in);
  }
  if (!added) {
    fail(added.error(), "out of memory");
    return {};
  }
  return in.result_count == 0U ? value{} : value{in.first_result};
}

MICROJIT_API value builder::one(opcode op, type t, std::uint8_t sub, value_list values, type result) noexcept {
  const instruction in = start(op, t, sub);
  words(values);
  gives(result);
  return end(in);
}

MICROJIT_API value_pair builder::two(opcode op, std::uint8_t sub, value_list values, type t) noexcept {
  const instruction in = start(op, t, sub);
  words(values);
  gives(t);
  gives(type::i1);
  const value first = end(in);
  return {first, result(first, 1)};
}

MICROJIT_API value builder::load(type t, const address &from) noexcept {
  const instruction in = start(opcode::load, t, 0, from.flags);
  word(from.where.index);
  word(static_cast<std::uint32_t>(from.offset));
  word(from.base.index);
  gives(t);
  return end(in);
}

MICROJIT_API value builder::load(type t, const address &from, value condition, block slow,
                                 value_list arguments) noexcept {
  const instruction in = start(opcode::load, t, 0, from.flags | attribute::has_slow);
  word(from.where.index);
  word(static_cast<std::uint32_t>(from.offset));
  word(from.base.index);
  word(condition.index);
  target(slow, arguments);
  gives(t);
  return end(in);
}

MICROJIT_API void builder::store(value stored, const address &to) noexcept {
  const instruction in = start(opcode::store, type_of(stored), 0, to.flags);
  word(to.where.index);
  word(static_cast<std::uint32_t>(to.offset));
  word(stored.index);
  word(to.base.index);
  end(in);
}

MICROJIT_API void builder::store(value stored, const address &to, value condition, block slow,
                                 value_list arguments) noexcept {
  const instruction in = start(opcode::store, type_of(stored), 0, to.flags | attribute::has_slow);
  word(to.where.index);
  word(static_cast<std::uint32_t>(to.offset));
  word(stored.index);
  word(to.base.index);
  word(condition.index);
  target(slow, arguments);
  end(in);
}

MICROJIT_API instruction builder::start_atomic(opcode op, type t, std::uint8_t sub, value_list values,
                                               const address &at, attributes slow) noexcept {
  const instruction in = start(op, t, sub, at.flags | slow);
  word(at.where.index);
  word(static_cast<std::uint32_t>(at.offset));
  words(values);
  word(at.base.index);
  return in;
}

MICROJIT_API value builder::atomic_load(type t, const address &from, memory_order order) noexcept {
  const instruction in = start_atomic(opcode::atomic_load, t, atomic_sub(order), {}, from, {});
  gives(t);
  return end(in);
}

MICROJIT_API value builder::atomic_load(type t, const address &from, memory_order order, value condition, block slow,
                                        value_list arguments) noexcept {
  const instruction in = start_atomic(opcode::atomic_load, t, atomic_sub(order), {}, from, attribute::has_slow);
  word(condition.index);
  target(slow, arguments);
  gives(t);
  return end(in);
}

MICROJIT_API void builder::atomic_store(value stored, const address &to, memory_order order) noexcept {
  const instruction in = start_atomic(opcode::atomic_store, type_of(stored), atomic_sub(order), {stored}, to, {});
  end(in);
}

MICROJIT_API void builder::atomic_store(value stored, const address &to, memory_order order, value condition,
                                        block slow, value_list arguments) noexcept {
  const instruction in =
      start_atomic(opcode::atomic_store, type_of(stored), atomic_sub(order), {stored}, to, attribute::has_slow);
  word(condition.index);
  target(slow, arguments);
  end(in);
}

MICROJIT_API value builder::atomic_rmw(atomic_op op, value with, const address &at, memory_order order) noexcept {
  const instruction in = start_atomic(opcode::atomic_rmw, type_of(with), atomic_sub(order, op), {with}, at, {});
  gives(type_of(with));
  return end(in);
}

MICROJIT_API value builder::atomic_rmw(atomic_op op, value with, const address &at, memory_order order, value condition,
                                       block slow, value_list arguments) noexcept {
  const instruction in =
      start_atomic(opcode::atomic_rmw, type_of(with), atomic_sub(order, op), {with}, at, attribute::has_slow);
  word(condition.index);
  target(slow, arguments);
  gives(type_of(with));
  return end(in);
}

MICROJIT_API value_pair builder::atomic_cmpxchg(value expected, value wanted, const address &at,
                                                memory_order order) noexcept {
  const instruction in =
      start_atomic(opcode::atomic_cmpxchg, type_of(expected), atomic_sub(order), {expected, wanted}, at, {});
  gives(type_of(expected));
  gives(type::i1);
  const value first = end(in);
  return {first, result(first, 1)};
}

MICROJIT_API value_pair builder::atomic_cmpxchg(value expected, value wanted, const address &at, memory_order order,
                                                value condition, block slow, value_list arguments) noexcept {
  const instruction in = start_atomic(opcode::atomic_cmpxchg, type_of(expected), atomic_sub(order), {expected, wanted},
                                      at, attribute::has_slow);
  word(condition.index);
  target(slow, arguments);
  gives(type_of(expected));
  gives(type::i1);
  const value first = end(in);
  return {first, result(first, 1)};
}

MICROJIT_API void builder::fence(memory_order order) noexcept {
  const instruction in = start(opcode::fence, type::i32, atomic_sub(order));
  end(in);
}

MICROJIT_API value builder::detour(value condition, value fast, block slow, value_list arguments) noexcept {
  const type t = type_of(fast);
  const instruction in = start(opcode::detour, t);
  words({condition, fast});
  target(slow, arguments);
  gives(t);
  return end(in);
}

MICROJIT_API value builder::stack_slot(std::uint32_t size, std::uint32_t alignment) noexcept {
  const instruction in = start(opcode::stack_slot, type::ptr);
  word(size);
  word(alignment);
  gives(type::ptr);
  return end(in);
}

MICROJIT_API value builder::call(symbol callee, value_list arguments) noexcept {
  return call_with(opcode::call, callee, value{}, arguments);
}

MICROJIT_API value builder::call_indirect(symbol like, value address, value_list arguments) noexcept {
  return call_with(opcode::call_indirect, like, address, arguments);
}

MICROJIT_API value builder::call_with(opcode op, symbol callee, value address, value_list arguments) noexcept {
  const instruction in = start(op, type::i32);
  if (callee.index >= m_.symbols_.size()) {
    fail(reloco::error::invalid_argument, "a call needs a function of this module");
    return {};
  }
  word(callee.index);
  words(arguments);
  if (is_indirect(op)) {
    word(address.index);
  }
  const signature shape = m_.symbols_[callee.index].shape;
  for (std::size_t i = 0; i < shape.result_count; ++i) {
    gives(m_.types_[std::size_t{shape.first} + shape.parameter_count + i]);
  }
  return end(in);
}

MICROJIT_API void builder::guard(value condition, block leave, value_list arguments) noexcept {
  const instruction in = start(opcode::guard, type::i1);
  word(condition.index);
  target(leave, arguments);
  end(in);
}

MICROJIT_API void builder::source(std::uint32_t position) noexcept {
  const instruction in = start(opcode::source, type::i32);
  word(position);
  end(in);
}

MICROJIT_API void builder::br(block to, value_list arguments) noexcept {
  const instruction in = start(opcode::br, type::i32);
  target(to, arguments);
  end(in);
}

MICROJIT_API void builder::br_if(value condition, block then, value_list then_arguments, block otherwise,
                                 value_list otherwise_arguments) noexcept {
  const instruction in = start(opcode::br_if, type::i1);
  word(condition.index);
  target(then, then_arguments);
  target(otherwise, otherwise_arguments);
  end(in);
}

MICROJIT_API void builder::begin_switch(value v, block otherwise, value_list arguments) noexcept {
  switch_ = start(opcode::switch_, type_of(v));
  in_switch_ = true;
  word(v.index);
  target(otherwise, arguments);
}

MICROJIT_API void builder::add_case(std::uint64_t number, block to, value_list arguments) noexcept {
  if (!in_switch_) {
    fail(reloco::error::invalid_argument, "a case needs a switch");
    return;
  }
  word(static_cast<std::uint32_t>(number & 0xFFFFFFFFU));
  word(static_cast<std::uint32_t>(number >> 32U));
  target(to, arguments);
}

MICROJIT_API void builder::end_switch() noexcept {
  if (!in_switch_) {
    fail(reloco::error::invalid_argument, "there is no switch to end");
    return;
  }
  in_switch_ = false;
  if (!failed_) {
    switch_.first_result = static_cast<std::uint32_t>(body().values_.size()); // constants may have been added
  }
  end(switch_);
}

MICROJIT_API void builder::ret(value_list values) noexcept {
  const instruction in = start(opcode::ret, type::i32);
  words(values);
  end(in);
}

MICROJIT_API void builder::tail_call(symbol callee, value_list arguments) noexcept {
  const instruction in = start(opcode::tail_call, type::i32);
  word(callee.index);
  words(arguments);
  end(in);
}

MICROJIT_API void builder::tail_call_indirect(symbol like, value address, value_list arguments) noexcept {
  const instruction in = start(opcode::tail_call_indirect, type::i32);
  word(like.index);
  words(arguments);
  word(address.index);
  end(in);
}

MICROJIT_API void builder::resume(value_list values) noexcept {
  const instruction in = start(opcode::resume, type::i32);
  words(values);
  end(in);
}

MICROJIT_API void builder::trap() noexcept {
  const instruction in = start(opcode::trap, type::i32);
  end(in);
}

MICROJIT_API reloco::expected<void, problem> builder::finish() noexcept {
  if (in_switch_) {
    fail(reloco::error::invalid_argument, "a switch has not been ended");
  }
  if (!failed_ && !body().variables_.types.empty()) {
    const auto done = detail::try_resolve_variables(m_, function_);
    if (!done) {
      failed_ = true;
      problem_ = done.error();
    }
    body().variables_ = detail::variable_table(m_.alloc_);
  }
  if (failed_) {
    return reloco::unexpected(problem_);
  }
  return verify(m_, body(), m_.alloc_);
}
