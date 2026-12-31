// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file allocation.ipp
 * @brief Out-of-line bodies for `allocation.hpp`, which includes this inside `namespace microjit::codegen`.
 */

MICROJIT_API reloco::result<void> allocation::try_put_in_order(const ir::function &f) noexcept {
  ir::detail::dominators tree(alloc_);
  RELOCO_RETURN_IF_ERROR(tree.try_compute(f));
  RELOCO_RETURN_IF_ERROR(order_.try_append(tree.layout()));
  normal_ = static_cast<std::uint32_t>(order_.size());
  for (const ir::block_kind kind : {ir::block_kind::slow, ir::block_kind::exit}) {
    for (std::uint32_t b = 0; b < f.blocks().size(); ++b) {
      if (f.blocks()[b].kind == kind) {
        RELOCO_RETURN_IF_ERROR(order_.try_push_back(b));
      }
    }
  }
  return {};
}

MICROJIT_API void allocation::use(std::uint32_t v, std::uint32_t at, std::uint32_t block) noexcept {
  lifetime &l = values_[v];
  l.end = at;
  l.last_block = block;
}

/** @brief The block @p to is a target of @p in, and its arguments start at the operand @p at: no moves if they match.
 */
MICROJIT_API void allocation::pair(const ir::function &f, const ir::instruction &in, std::uint32_t to,
                                   std::uint32_t at) noexcept {
  const ir::block_info info = f.blocks()[to];
  if (info.kind == ir::block_kind::slow) {
    return; // its arguments go through memory
  }
  for (std::uint32_t k = 0; k < info.shape.parameter_count; ++k) {
    const std::uint32_t v = f.operands(in)[std::size_t{at} + k];
    const std::uint32_t parameter = info.first_parameter + k;
    values_[v].partner = parameter;
    if (values_[parameter].partner == none && f.values()[v].kind != ir::value_kind::constant) {
      values_[parameter].partner = v;
    }
  }
}

MICROJIT_API void allocation::define(std::uint32_t v, std::uint32_t at) noexcept {
  values_[v].start = at;
  values_[v].end = at;
}

/** @brief Finds the first definition and the last use of each value, the calls, and the ends of the loops. */
MICROJIT_API reloco::result<void> allocation::try_measure(const ir::function &f, const selection &chosen,
                                                          register_file regs) noexcept {
  RELOCO_RETURN_IF_ERROR(values_.try_resize(f.values().size(), lifetime{}));
  RELOCO_RETURN_IF_ERROR(changed_.try_resize(f.blocks().size(), 0U));
  RELOCO_RETURN_IF_ERROR(farthest_.try_resize(std::size_t{2} * order_.size(), 0U));
  reloco::vector<std::uint32_t> place(alloc_); // of each block in the order
  RELOCO_RETURN_IF_ERROR(place.try_resize(f.blocks().size(), 0U));
  for (std::uint32_t i = 0; i < order_.size(); ++i) {
    place[order_[i]] = i;
  }
  const ir::block_info entry = f.blocks()[0];
  for (std::uint32_t k = 0; k < entry.shape.parameter_count && k < regs.arguments.size(); ++k) {
    values_[std::size_t{entry.first_parameter} + k].argument = regs.arguments[k];
  }
  std::uint32_t number = 0;
  for (std::uint32_t i = 0; i < order_.size(); ++i) {
    const std::uint32_t b = order_[i];
    const ir::block_info &info = f.blocks()[b];
    if (i == normal_) {
      rare_from_ = 2U * number;
    }
    for (std::uint32_t k = 0; k < info.shape.parameter_count; ++k) {
      define(info.first_parameter + k, 2U * number);
    }
    ++number;
    for (std::uint32_t at = info.first; at != none; at = f.instructions()[at].next, ++number) {
      const ir::instruction &in = f.instructions()[at];
      if (chosen.is_absorbed(at)) {
        continue;
      }
      if (in.op == ir::opcode::call) {
        RELOCO_RETURN_IF_ERROR(calls_.try_push_back(2U * number));
        changed_[b] |= regs.lost;
        for (std::size_t k = 0; k < regs.arguments.size() && k + 1U < in.operand_count; ++k) {
          values_[f.operands(in)[k + 1U]].argument = regs.arguments[k];
        }
      }
      chosen.visit_read(f, in, [&](ir::value v) { use(v.index, 2U * number, i); });
      const reloco::span<const std::uint32_t> words = f.operands(in);
      ir::visit_operand_places(
          words, in, [](std::size_t) {},
          [&](std::size_t at_target) {
            const std::uint32_t to = words[at_target];
            pair(f, in, to, static_cast<std::uint32_t>(at_target) + 2U);
            if (place[to] <= i) {
              set_farthest(place[to], 2U * number + 1U);
            }
          });
      for (std::uint32_t k = 0; k < in.result_count; ++k) {
        define(in.first_result + k, 2U * number + 1U);
      }
    }
  }
  return expiring_.try_resize(std::size_t{number} + 1U, none);
}

MICROJIT_API void allocation::set_farthest(std::uint32_t at, std::uint32_t end) noexcept {
  for (std::size_t i = at + order_.size(); i > 0U; i /= 2U) {
    farthest_[i] = farthest_[i] < end ? end : farthest_[i];
  }
}

/** @brief The end of the last loop whose header is in this range of `order_`, both ends included; 0 if there is none.
 */
MICROJIT_API std::uint32_t allocation::farthest(std::uint32_t first, std::uint32_t last) const noexcept {
  std::uint32_t most = 0;
  std::size_t low = first + order_.size();
  std::size_t high = last + order_.size() + 1U;
  for (; low < high; low /= 2U, high /= 2U) {
    if (low % 2U == 1U) {
      most = most < farthest_[low] ? farthest_[low] : most;
      ++low;
    }
    if (high % 2U == 1U) {
      --high;
      most = most < farthest_[high] ? farthest_[high] : most;
    }
  }
  return most;
}

/**
 * @brief A value that is alive where a loop starts, and older than it, is needed in every round: it lives to the end.
 *
 * `farthest_` first holds the end of each loop alone. Going backwards over the headers makes it the end of everything
 * that has to live as long, through loops that start inside of others and end after them. One look is enough then.
 */
MICROJIT_API reloco::result<void> allocation::try_widen(const ir::function &f) noexcept {
  reloco::vector<std::uint32_t> starts(alloc_); // when each block starts
  RELOCO_RETURN_IF_ERROR(starts.try_reserve(order_.size()));
  std::uint32_t number = 0;
  for (const std::uint32_t b : order_) {
    RELOCO_RETURN_IF_ERROR(starts.try_push_back(2U * number));
    ++number;
    for (std::uint32_t at = f.blocks()[b].first; at != none; at = f.instructions()[at].next) {
      ++number;
    }
  }
  for (std::uint32_t i = normal_; i-- > 0U;) {
    const std::uint32_t end = farthest_[i + order_.size()];
    if (end == 0U) {
      continue;
    }
    // The block in which the loop ends: the last that starts before.
    std::uint32_t low = i;
    std::uint32_t high = static_cast<std::uint32_t>(order_.size());
    while (high - low > 1U) {
      const std::uint32_t middle = low + (high - low) / 2U;
      (starts[middle] <= end ? low : high) = middle;
    }
    set_farthest(i, farthest(i, low));
  }
  for (std::uint32_t i = 0; i < normal_; ++i) {
    const ir::block_info &info = f.blocks()[order_[i]];
    for (std::uint32_t k = 0; k < info.shape.parameter_count; ++k) {
      widen(info.first_parameter + k, i);
    }
    for (std::uint32_t at = info.first; at != none; at = f.instructions()[at].next) {
      const ir::instruction &in = f.instructions()[at];
      for (std::uint32_t k = 0; k < in.result_count; ++k) {
        widen(in.first_result + k, i);
      }
    }
  }
  return {};
}

MICROJIT_API void allocation::widen(std::uint32_t v, std::uint32_t home_block) noexcept {
  const std::uint32_t last = values_[v].last_block;
  if (last > home_block) {
    const std::uint32_t end = farthest(home_block + 1U, last);
    values_[v].end = values_[v].end < end ? end : values_[v].end;
  }
}

/** @brief Something is called after the value is defined and before it is last used. */
MICROJIT_API bool allocation::crosses_call(const lifetime &l) const noexcept {
  std::size_t low = 0; // the first call after the start
  std::size_t high = calls_.size();
  while (low < high) {
    const std::size_t middle = low + (high - low) / 2U;
    if (calls_[middle] <= l.start) {
      low = middle + 1U;
    } else {
      high = middle;
    }
  }
  return low < calls_.size() && calls_[low] < l.end;
}

/** @brief Slots of values that ended before @p number can be used again. */
MICROJIT_API reloco::result<void> allocation::try_release_slots(std::uint32_t number) noexcept {
  for (std::uint32_t v = expiring_[number]; v != none; v = next_expiring_[v]) {
    // A slow block may use what an earlier one is done with, but it may run before that: what the main code has put
    // into a slot stays there to the end.
    if (!rare_ || values_[v].start >= rare_from_) {
      RELOCO_RETURN_IF_ERROR(free_.try_push_back(free_slot{values_[v].home.index, values_[v].end}));
    }
  }
  return {};
}

MICROJIT_API reloco::result<void> allocation::try_give_slot(std::uint32_t v) noexcept {
  lifetime &l = values_[v];
  l.home = location{location::kind::slot, slots_};
  bool found = false;
  // A value that loses its register needs a slot that was free from its start on. A short look is enough.
  for (std::size_t i = free_.size(), looks = 0; i > 0U && looks < 8U && !found; ++looks) {
    --i;
    if (free_[i].since < l.start) {
      l.home.index = free_[i].slot;
      free_[i] = free_[free_.size() - 1U];
      RELOCO_RETURN_IF_ERROR(free_.try_pop_back());
      found = true;
    }
  }
  slots_ += found ? 0U : 1U;
  next_expiring_[v] = expiring_[l.end / 2U];
  expiring_[l.end / 2U] = v;
  return {};
}

/** @brief The register of @p free that saves a move, `none` if there is none: @p wanted is the last choice. */
MICROJIT_API std::uint32_t allocation::wished(const lifetime &l, std::uint32_t free,
                                              std::uint32_t wanted) const noexcept {
  const auto fits = [&](std::uint32_t r) { return r < 32U && ((free >> r) & 1U) != 0U; };
  // The partner, or if that has no home yet, another argument for the same parameter.
  std::uint32_t v = l.partner;
  for (unsigned steps = 0; steps < 2U && v != none; ++steps) {
    const lifetime &other = values_[v];
    if (other.home.where == location::kind::reg && fits(other.home.index)) {
      return other.home.index;
    }
    v = other.partner;
  }
  return fits(l.argument) ? l.argument : fits(wanted) ? wanted : none;
}

/** @brief Gives @p v, which starts now, a home: a register that saves a move if that can be. */
MICROJIT_API reloco::result<void> allocation::try_place(std::uint32_t v, register_file regs,
                                                        std::uint32_t wanted) noexcept {
  const lifetime l = values_[v];
  const std::uint32_t suitable = crosses_call(l) ? regs.kept : regs.lost | regs.kept;
  std::uint32_t free = 0;
  std::uint32_t victim = none; // the register whose value lives longest
  for (std::uint32_t left = suitable; left != 0U; left &= left - 1U) {
    const std::uint32_t r = reloco::trailing_zeros(left);
    if (active_[r].value == none || active_[r].end < l.start) {
      free |= 1U << r;
    } else if (victim == none || active_[r].end > active_[victim].end) {
      victim = r;
    }
  }
  std::uint32_t chosen = victim;
  if (free != 0U) {
    const std::uint32_t cheap = (free & regs.lost) != 0U ? free & regs.lost
                                : (free & used_) != 0U   ? free & used_
                                                         : free;
    const std::uint32_t best = wished(l, free, wanted);
    chosen = best != none ? best : reloco::trailing_zeros(cheap);
  } else if (victim == none || active_[victim].end <= l.end) {
    return try_give_slot(v);
  } else {
    RELOCO_RETURN_IF_ERROR(try_give_slot(active_[victim].value));
  }
  active_[chosen] = active{v, l.end};
  values_[v].home = location{location::kind::reg, chosen};
  used_ |= 1U << chosen;
  return {};
}

MICROJIT_API reloco::result<void> allocation::try_assign(const ir::function &f, const selection &chosen,
                                                         register_file regs) noexcept {
  RELOCO_RETURN_IF_ERROR(next_expiring_.try_resize(values_.size(), none));
  std::uint32_t number = 0;
  for (std::uint32_t i = 0; i < order_.size(); ++i) {
    const ir::block_info &info = f.blocks()[order_[i]];
    if (number > 0U) {
      RELOCO_RETURN_IF_ERROR(try_release_slots(number - 1U));
    }
    if (i == normal_) {
      rare_ = true;
      free_.clear();
    }
    // First those that could stay where they arrive, before another one takes that.
    for (const bool stays : {true, false}) {
      for (std::uint32_t k = 0; k < info.shape.parameter_count; ++k) {
        const std::uint32_t r = values_[std::size_t{info.first_parameter} + k].argument;
        const bool can = r != none && (((regs.lost | regs.kept) >> r) & 1U) != 0U;
        if (can == stays) {
          RELOCO_RETURN_IF_ERROR(try_place(info.first_parameter + k, regs, none));
        }
      }
    }
    ++number;
    for (std::uint32_t at = info.first; at != none; at = f.instructions()[at].next, ++number) {
      RELOCO_RETURN_IF_ERROR(try_release_slots(number - 1U));
      const ir::instruction &in = f.instructions()[at];
      if (chosen.is_absorbed(at)) {
        continue;
      }
      std::uint32_t wanted = none; // the register of the first operand, which saves a move if it is free now
      auto on_value = [&](ir::value v) {
        const lifetime &l = values_[v.index];
        if (wanted == none && l.home.where == location::kind::reg && l.end == 2U * number) {
          wanted = l.home.index;
        }
      };
      if (in.result_count > 0U && in.op != ir::opcode::call) {
        chosen.visit_read(f, in, on_value);
      }
      for (std::uint32_t k = 0; k < in.result_count; ++k) {
        if (!chosen.in_flags(in.first_result + k)) {
          RELOCO_RETURN_IF_ERROR(try_place(in.first_result + k, regs, wanted));
        }
      }
    }
  }
  return {};
}

MICROJIT_API reloco::result<void> allocation::try_compute(const ir::function &f, const selection &chosen,
                                                          register_file regs) noexcept {
  RELOCO_RETURN_IF_ERROR(try_put_in_order(f));
  RELOCO_RETURN_IF_ERROR(try_measure(f, chosen, regs));
  RELOCO_RETURN_IF_ERROR(try_widen(f));
  RELOCO_RETURN_IF_ERROR(try_assign(f, chosen, regs));
  for (std::uint32_t v = 0; v < values_.size(); ++v) {
    const ir::value_info &info = f.values()[v];
    if (values_[v].home.where == location::kind::reg) {
      const std::uint32_t b =
          info.kind == ir::value_kind::parameter ? info.definition : f.instructions()[info.definition].parent;
      changed_[b] |= 1U << values_[v].home.index;
    }
  }
  return {};
}
