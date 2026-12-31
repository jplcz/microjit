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
  if (results.size() > (kind == block_kind::slow ? 1U : 0U)) {
    fail(reloco::error::invalid_argument, "only a slow block has a result, and only one");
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
  const std::uint32_t last = body().blocks_[current_].last;
  if (in_switch_) {
    fail(reloco::error::invalid_argument, "a switch has not been ended");
  } else if (last != handle<void>::none && is_terminator(body().instructions_[last].op)) {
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
  const reloco::result<void> added = body().try_append(in);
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
  if (failed_) {
    return reloco::unexpected(problem_);
  }
  return verify(m_, body(), m_.alloc_);
}
