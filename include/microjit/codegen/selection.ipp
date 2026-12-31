// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file selection.ipp
 * @brief Out-of-line bodies for `selection.hpp`, which includes this inside `namespace microjit::codegen`.
 */

MICROJIT_API reloco::optional<std::size_t> condition_operand(const ir::instruction &in) noexcept {
  switch (in.op) {
  case ir::opcode::select:
  case ir::opcode::detour:
  case ir::opcode::guard:
  case ir::opcode::br_if:
    return std::size_t{0};
  case ir::opcode::load:
  case ir::opcode::store:
  case ir::opcode::atomic_load:
  case ir::opcode::atomic_store:
  case ir::opcode::atomic_rmw:
  case ir::opcode::atomic_cmpxchg:
    if (in.flags.contains(ir::attribute::has_slow)) {
      return ir::pointer_operand(in.op) + std::size_t{1};
    }
    return reloco::nullopt;
  default:
    return reloco::nullopt;
  }
}

MICROJIT_API reloco::result<void> selection::try_count(const ir::function &f) noexcept {
  const std::size_t count = f.instructions().size();
  RELOCO_RETURN_IF_ERROR(absorbed_.try_resize(count, false));
  RELOCO_RETURN_IF_ERROR(user_.try_resize(count, none));
  RELOCO_RETURN_IF_ERROR(writes_before_.try_resize(count, 0U));
  RELOCO_RETURN_IF_ERROR(uses_.try_resize(f.values().size(), 0U));
  RELOCO_RETURN_IF_ERROR(claims_.try_resize(f.values().size(), 0U));
  RELOCO_RETURN_IF_ERROR(in_flags_.try_resize(f.values().size(), false));
  for (const ir::block_info &b : f.blocks()) {
    std::uint32_t writes = 0;
    for (std::uint32_t i = b.first; i != none; i = f.instructions()[i].next) {
      const ir::instruction in = f.instructions()[i];
      writes_before_[i] = writes;
      // No load is done after an atomic access or a fence that was before it.
      const bool may_write = in.op == ir::opcode::store || ir::is_atomic(in.op) || in.op == ir::opcode::fence ||
                             ir::is_call(in.op) || in.op == ir::opcode::detour ||
                             in.flags.contains(ir::attribute::has_slow);
      writes += may_write ? 1U : 0U;
      ir::visit_operands(f, in, [&](ir::value v) { ++uses_[v.index]; }, [](ir::block, std::uint32_t) {});
    }
  }
  return {};
}

/** @brief The instruction that gives @p v, if it is a @p op in the block of @p user. */
MICROJIT_API reloco::optional<ir::instruction> selection::made_near(const ir::function &f, std::uint32_t v,
                                                                    std::uint32_t user, ir::opcode op) const noexcept {
  const ir::value_info info = f.values()[v];
  if (info.kind != ir::value_kind::result) {
    return reloco::nullopt;
  }
  const ir::instruction in = f.instructions()[info.definition];
  if (in.op != op || in.parent != f.instructions()[user].parent) {
    return reloco::nullopt;
  }
  return in;
}

/** @brief @p user can do what gives @p v itself. */
MICROJIT_API void selection::claim(const ir::function &f, std::uint32_t v, std::uint32_t user) noexcept {
  ++claims_[v];
  user_[f.values()[v].definition] = user;
}

/** @brief The instruction that does @p i, or `none` if there are several. */
MICROJIT_API std::uint32_t selection::done_at(std::uint32_t i) const noexcept { return absorbed_[i] ? user_[i] : i; }

/** @brief The address of the access @p i, if it is a pointer and an index. */
MICROJIT_API void selection::claim_address(const ir::function &f, const selection_rules &rules,
                                           std::uint32_t i) noexcept {
  const ir::instruction in = f.instructions()[i];
  const std::uint32_t pointer = f.operands(in)[in.op == ir::opcode::load ? 2U : 3U];
  if (!rules.indexed_access || (!rules.indexed_offset && f.operands(in)[1] != 0U)) {
    return;
  }
  for (const ir::opcode op : {ir::opcode::ptradd, ir::opcode::ptradd_s}) {
    const reloco::optional<ir::instruction> sum = made_near(f, pointer, i, op);
    if (!sum) {
      continue;
    }
    const bool fits =
        ir::integer_bits(sum.value().of) == rules.pointer_bits ||
        (op == ir::opcode::ptradd && rules.free_zext && ir::integer_bits(sum.value().of) < rules.pointer_bits);
    const std::uint32_t index = f.operands(sum.value())[1];
    if (fits && f.values()[index].kind != ir::value_kind::constant) {
      claim(f, pointer, i);
    }
  }
}

/** @brief The operand @p k of @p i, if it is shifted left by a small constant. */
MICROJIT_API bool selection::claim_shifted(const ir::function &f, const selection_rules &rules, std::uint32_t i,
                                           std::size_t k) noexcept {
  const std::uint32_t v = f.operands(f.instructions()[i])[k];
  const reloco::optional<ir::instruction> shifted = made_near(f, v, i, ir::opcode::integer);
  if (!shifted || shifted.value().sub != static_cast<std::uint8_t>(ir::int_op::shl)) {
    return false;
  }
  const ir::value_info amount = f.values()[f.operands(shifted.value())[1]];
  // An index that is only added is an operand of a sum; as a part of an address, it is not.
  const std::uint8_t most = absorbed_[i] ? rules.most_shift : rules.most_sum_shift;
  if (amount.kind != ir::value_kind::constant || f.constants()[amount.definition] > most) {
    return false;
  }
  claim(f, v, i);
  return true;
}

/**
 * @brief The operand @p k of @p i, if it is a load that nothing else uses, and can be done as late as @p i.
 *
 * With two users it would be loaded twice, and another thread may write in between. A load with a slow block counts as
 * a write, so it is never done later.
 */
MICROJIT_API bool selection::claim_load(const ir::function &f, std::uint32_t i, std::size_t k) noexcept {
  const std::uint32_t v = f.operands(f.instructions()[i])[k];
  const reloco::optional<ir::instruction> load = made_near(f, v, i, ir::opcode::load);
  const std::uint32_t at = done_at(i);
  if (!load || at == none || uses_[v] != 1U ||
      load.value().flags.intersects(ir::attribute::volatile_ | ir::attribute::big) ||
      writes_before_[f.values()[v].definition] != writes_before_[at]) {
    return false;
  }
  claim(f, v, i);
  return true;
}

MICROJIT_API void selection::claim_operands(const ir::function &f, const selection_rules &rules,
                                            std::uint32_t i) noexcept {
  const ir::instruction in = f.instructions()[i];
  if (in.op == ir::opcode::icmp) {
    if (rules.compare_memory && !claim_load(f, i, 1)) {
      static_cast<void>(claim_load(f, i, 0));
    }
    return;
  }
  const auto is_constant = [&](std::size_t k) {
    return f.values()[f.operands(in)[k]].kind == ir::value_kind::constant;
  };
  // The sum of narrower ones would have to be cut off.
  if (in.sub == static_cast<std::uint8_t>(ir::int_op::add) && ir::integer_bits(in.of) >= 32U &&
      rules.most_sum_shift > 0U && !is_constant(0) && !is_constant(1) && !claim_shifted(f, rules, i, 1)) {
    static_cast<void>(claim_shifted(f, rules, i, 0));
  }
}

/** @brief Whether @p i is absorbed, and what it could absorb. All that uses it has been decided. */
MICROJIT_API void selection::decide(const ir::function &f, const selection_rules &rules, std::uint32_t i) noexcept {
  const ir::instruction in = f.instructions()[i];
  if (in.result_count == 1U && uses_[in.first_result] > 0U) {
    absorbed_[i] = claims_[in.first_result] == uses_[in.first_result] || (in.op == ir::opcode::zext && rules.free_zext);
  }
  const std::uint32_t user = absorbed_[i] ? user_[i] : none;
  user_[i] = user != none && uses_[in.first_result] == 1U ? done_at(user) : none;

  const reloco::optional<std::size_t> condition = condition_operand(in);
  if (condition && rules.compare_and_use) {
    claim_condition(f, rules, f.operands(in)[condition.value()], i);
  }
  switch (in.op) {
  case ir::opcode::load:
  case ir::opcode::store:
    claim_address(f, rules, i);
    return;
  case ir::opcode::ptradd:
  case ir::opcode::ptradd_s:
    // A narrower one would lose the bits that are shifted out.
    if (rules.most_shift + rules.most_sum_shift > 0 && ir::integer_bits(in.of) == rules.pointer_bits) {
      static_cast<void>(claim_shifted(f, rules, i, 1));
    }
    return;
  case ir::opcode::integer:
    if (absorbed_[i] && is_opposite(f, in)) {
      claim_condition(f, rules, f.operands(in)[0], i);
      return;
    }
    claim_operands(f, rules, i);
    return;
  case ir::opcode::icmp:
    claim_operands(f, rules, i);
    return;
  default:
    return;
  }
}

/** @brief `xor.i1 x, 1` */
MICROJIT_API bool selection::is_opposite(const ir::function &f, const ir::instruction &in) const noexcept {
  if (in.op != ir::opcode::integer || in.of != ir::type::i1 || in.sub != static_cast<std::uint8_t>(ir::int_op::xor_)) {
    return false;
  }
  const ir::value_info other = f.values()[f.operands(in)[1]];
  return other.kind == ir::value_kind::constant && f.constants()[other.definition] == 1U;
}

/** @brief The condition @p v of @p user, if that can compare, or use the opposite. */
MICROJIT_API void selection::claim_condition(const ir::function &f, const selection_rules &rules, std::uint32_t v,
                                             std::uint32_t user) noexcept {
  if (made_near(f, v, user, ir::opcode::icmp)) {
    claim(f, v, user);
    return;
  }
  const reloco::optional<ir::instruction> made = made_near(f, v, user, ir::opcode::integer);
  if (rules.keep_in_flags && made && is_opposite(f, made.value())) {
    claim(f, v, user);
  }
}

/** @brief The next instruction in the block for which there is code. */
MICROJIT_API std::uint32_t selection::next_done(const ir::function &f, std::uint32_t i) const noexcept {
  i = f.instructions()[i].next;
  while (i != none && (absorbed_[i] || f.instructions()[i].op == ir::opcode::source)) {
    i = f.instructions()[i].next;
  }
  return i;
}

/** @brief Whether the second result of @p i does. */
MICROJIT_API bool selection::stays_in_flags(const ir::function &f, std::uint32_t i) const noexcept {
  const ir::instruction in = f.instructions()[i];
  const bool carries = in.op == ir::opcode::add_carry || in.op == ir::opcode::sub_borrow;
  const bool exchanged = in.op == ir::opcode::atomic_cmpxchg && !in.flags.contains(ir::attribute::has_slow);
  if (!exchanged && (in.of != ir::type::i32 || (!carries && in.op != ir::opcode::overflow))) {
    return false;
  }
  const std::uint32_t flag = in.first_result + 1U;
  std::uint32_t next = next_done(f, i);
  if (uses_[flag] == 0U || next == none) {
    return false;
  }
  const ir::instruction after = f.instructions()[next];
  if (carries && after.op == in.op && after.of == in.of && uses_[flag] == 1U && f.operands(after)[2] == flag) {
    return true;
  }
  std::uint32_t found = 0;       // uses of it
  std::uint32_t opposite = none; // the one value that is its opposite
  std::uint32_t found_opposite = 0;
  while (next != none) {
    const ir::instruction user = f.instructions()[next];
    const reloco::optional<std::size_t> at = condition_operand(user);
    if (!at) {
      break;
    }
    const std::uint32_t v = f.operands(user)[at.value()];
    const reloco::optional<ir::instruction> inner = absorbed(f, v);
    if (v == flag) {
      ++found;
    } else if (inner && is_opposite(f, inner.value()) && f.operands(inner.value())[0] == flag &&
               (opposite == none || opposite == v)) {
      opposite = v;
      ++found_opposite;
    } else {
      break;
    }
    if (user.op != ir::opcode::select) {
      break; // others may change the flags
    }
    next = next_done(f, next);
  }
  return found + (opposite != none ? 1U : 0U) == uses_[flag] && (opposite == none || found_opposite == uses_[opposite]);
}

MICROJIT_API reloco::result<void> selection::try_compute(const ir::function &f, const selection_rules &rules) noexcept {
  RELOCO_RETURN_IF_ERROR(try_count(f));
  for (const ir::block_info &b : f.blocks()) {
    list_.clear();
    for (std::uint32_t i = b.first; i != none; i = f.instructions()[i].next) {
      RELOCO_RETURN_IF_ERROR(list_.try_push_back(i));
    }
    for (std::size_t n = list_.size(); n-- > 0U;) {
      const std::uint32_t i = list_[n];
      decide(f, rules, i);
    }
    for (std::size_t n = 0; rules.keep_in_flags && n < list_.size(); ++n) {
      const std::uint32_t i = list_[n];
      if (stays_in_flags(f, i)) {
        in_flags_[std::size_t{f.instructions()[i].first_result} + 1U] = true;
      }
    }
  }
  return {};
}
