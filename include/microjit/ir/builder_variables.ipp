// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file builder_variables.ipp
 * @brief How `builder::finish` turns variables into parameters of blocks. `builder.hpp` includes this inside
 * `namespace microjit::ir`.
 *
 * It follows Braun et al., "Simple and Efficient Construction of Static Single Assignment Form", but works once all
 * blocks are there. So nobody has to tell when all the ways to a block are known.
 */

namespace detail {

/** @brief Works on one function, whose blocks are all there. */
class RELOCO_OWNER variable_resolver {
public:
  static constexpr std::uint32_t none = handle<void>::none;

  variable_resolver(module &m RELOCO_LIFETIMEBOUND, std::uint32_t body) noexcept
      : m_(m), f_(m.functions_[body]), table_(f_.variables_), sorted_(m.alloc_), edges_(m.alloc_), last_in_(m.alloc_),
        is_reached_(m.alloc_), needs_(m.alloc_), arguments_(m.alloc_), replaced_(m.alloc_), need_of_(m.alloc_),
        stack_(m.alloc_), first_kept_(m.alloc_), last_kept_(m.alloc_), types_(m.alloc_), words_(m.alloc_) {}

  /** @brief So much is remembered that a hostile program could use up the memory. */
  [[nodiscard]] static bool is_too_large(const module &m, const function &f) noexcept {
    const std::size_t most = m.most_.instructions;
    return f.values_.size() / 8U >= most || f.variables_.cells.size() / 8U >= most ||
           f.variables_.sets.size() / 8U >= most;
  }

  [[nodiscard]] reloco::expected<void, problem> try_run() noexcept {
    const reloco::result<void> done = try_steps();
    if (failed_) {
      return reloco::unexpected(problem_);
    }
    if (!done) {
      return reloco::unexpected(problem{done.error(), "out of memory", none, none});
    }
    return {};
  }

private:
  /** @brief The instruction @p from may go to a block, whose edges are a list. */
  struct edge {
    std::uint32_t from = 0;
    std::uint32_t next = none;
  };
  /** @brief A cell whose value at the start of its block is needed. */
  struct need {
    std::uint32_t cell = 0;
    std::uint32_t first = 0; ///< Its part of `arguments_`: what the ways to the block give.
    std::uint32_t count = 0;
    std::uint32_t first_user = none; ///< A list of `arguments_` that are the value of this one.
    std::uint32_t last_user = none;
    std::uint32_t next_kept = none; ///< The next that becomes a parameter of the same block.
    bool waits = false;             ///< Is in `stack_`.
  };
  struct argument {
    std::uint32_t of = none;
    std::uint32_t to = 0; ///< The need that it is for.
    std::uint32_t next = none;
  };

  [[nodiscard]] reloco::result<void> try_steps() noexcept {
    RELOCO_RETURN_IF_ERROR(try_sort_sets());
    RELOCO_RETURN_IF_ERROR(try_find_edges());
    RELOCO_RETURN_IF_ERROR(try_find_needs());
    RELOCO_RETURN_IF_ERROR(try_leave_out());
    RELOCO_RETURN_IF_ERROR(try_add_parameters());
    for (std::uint32_t i = 0; i < f_.instructions_.size(); ++i) {
      RELOCO_RETURN_IF_ERROR(try_rewrite(i));
    }
    return {};
  }

  [[nodiscard]] reloco::unexpected<reloco::error> fail(const char *RELOCO_STATIC_STR message,
                                                       std::uint32_t b) noexcept {
    failed_ = true;
    problem_ = problem{reloco::error::invalid_argument, message, b, none};
    return reloco::unexpected(reloco::error::invalid_argument);
  }

  /** @brief Those of each cell together, still in the order of their places. */
  [[nodiscard]] reloco::result<void> try_sort_sets() noexcept {
    for (std::size_t i = 0; i < table_.sets.size(); ++i) {
      ++table_.cells[table_.sets[i].cell].set_count;
    }
    std::uint32_t first = 0;
    for (std::size_t c = 0; c < table_.cells.size(); ++c) {
      table_.cells[c].first_set = first;
      first += table_.cells[c].set_count;
      table_.cells[c].set_count = 0;
    }
    RELOCO_RETURN_IF_ERROR(sorted_.try_resize(table_.sets.size(), variable_set{}));
    for (std::size_t i = 0; i < table_.sets.size(); ++i) {
      const variable_set each = table_.sets[i];
      const variable_cell cell = table_.cells[each.cell];
      sorted_[std::size_t{cell.first_set} + cell.set_count] = each;
      ++table_.cells[each.cell].set_count;
    }
    return {};
  }

  /** @brief Only in blocks that can be reached. What others give does not matter: in them, a value may even come from
   * itself. */
  [[nodiscard]] reloco::result<void> try_find_edges() noexcept {
    RELOCO_RETURN_IF_ERROR(last_in_.try_resize(f_.blocks_.size(), none));
    RELOCO_RETURN_IF_ERROR(is_reached_.try_resize(f_.blocks_.size(), false));
    is_reached_[0] = true;
    RELOCO_RETURN_IF_ERROR(stack_.try_push_back(0U));
    while (!stack_.empty()) {
      const std::uint32_t b = stack_[stack_.size() - 1U];
      stack_.truncate(stack_.size() - 1U);
      for (std::uint32_t i = f_.blocks_[b].first; i != none; i = f_.instructions_[i].next) {
        reloco::result<void> added;
        visit_operands(
            f_, f_.instructions_[i], [](value) {},
            [&](block to, std::uint32_t) {
              if (added) {
                added = try_add_edge(i, to.index);
              }
            });
        RELOCO_RETURN_IF_ERROR(added);
      }
    }
    return {};
  }

  [[nodiscard]] reloco::result<void> try_add_edge(std::uint32_t from, std::uint32_t to) noexcept {
    const std::uint32_t last = last_in_[to];
    if (last != none && edges_[last].from == from) {
      return {}; // two targets of one instruction are given the same
    }
    last_in_[to] = static_cast<std::uint32_t>(edges_.size());
    RELOCO_RETURN_IF_ERROR(edges_.try_push_back(edge{from, last}));
    if (is_reached_[to]) {
      return {};
    }
    is_reached_[to] = true;
    return stack_.try_push_back(to);
  }

  /** @brief The value of the variable @p v at the instruction @p at of the block @p b. A block has been asked for it
   * that is @p read_in. */
  [[nodiscard]] reloco::result<std::uint32_t> try_value_at(std::uint32_t b, std::uint32_t v, std::uint32_t at,
                                                           std::uint32_t read_in) noexcept {
    const std::uint32_t c = RELOCO_TRY(table_.try_cell(b, v));
    const variable_cell cell = table_.cells[c];
    // The number of sets up to there.
    std::uint32_t first = 0;
    std::uint32_t last = cell.set_count;
    while (first < last) {
      const std::uint32_t middle = first + (last - first) / 2U;
      if (sorted_[std::size_t{cell.first_set} + middle].at <= at) {
        first = middle + 1U;
      } else {
        last = middle;
      }
    }
    if (first > 0U) {
      return sorted_[std::size_t{cell.first_set} + first - 1U].to;
    }
    if (cell.entered != none) {
      return cell.entered;
    }
    if (!is_reached_[b]) {
      const value zero = RELOCO_TRY(f_.try_add_constant(table_.types[v], 0));
      return zero.index;
    }
    if (is_too_large(m_, f_)) {
      return fail("the function is too large", b);
    }
    const auto entered = static_cast<std::uint32_t>(f_.values_.size());
    RELOCO_RETURN_IF_ERROR(f_.try_add_value(value_kind::parameter, table_.types[v], b));
    table_.cells[c].entered = entered;
    table_.cells[c].read_in = read_in;
    RELOCO_RETURN_IF_ERROR(try_add_need(c));
    return entered;
  }

  [[nodiscard]] reloco::result<void> try_add_need(std::uint32_t cell) noexcept {
    need added;
    added.cell = cell;
    return needs_.try_push_back(added);
  }

  /** @brief Goes back from each `get` until the ways to it have all set the variable. */
  [[nodiscard]] reloco::result<void> try_find_needs() noexcept {
    const std::size_t asked = table_.cells.size();
    for (std::uint32_t c = 0; c < asked; ++c) {
      if (table_.cells[c].entered != none) {
        RELOCO_RETURN_IF_ERROR(try_add_need(c));
      }
    }
    for (std::uint32_t n = 0; n < needs_.size(); ++n) { // they become more
      const variable_cell cell = table_.cells[needs_[n].cell];
      if (cell.in == 0U) {
        return fail("a variable is read that may not have been set", cell.read_in);
      }
      const auto first = static_cast<std::uint32_t>(arguments_.size());
      for (std::uint32_t e = last_in_[cell.in]; e != none; e = edges_[e].next) {
        const std::uint32_t from = edges_[e].from;
        const std::uint32_t given =
            RELOCO_TRY(try_value_at(f_.instructions_[from].parent, cell.of, from, cell.read_in));
        if (arguments_.size() / 8U >= m_.most_.instructions) {
          return fail("the function is too large", cell.in);
        }
        RELOCO_RETURN_IF_ERROR(arguments_.try_push_back(argument{given, n, none}));
      }
      needs_[n].first = first;
      needs_[n].count = static_cast<std::uint32_t>(arguments_.size()) - first;
    }
    return {};
  }

  /** @brief What is used instead of the value @p v in the end. */
  [[nodiscard]] std::uint32_t final_of(std::uint32_t v) noexcept {
    std::uint32_t last = v;
    while (last < replaced_.size() && replaced_[last] != none) {
      last = replaced_[last];
    }
    while (v != last) { // the next time is faster
      const std::uint32_t next = replaced_[v];
      replaced_[v] = last;
      v = next;
    }
    return last;
  }

  [[nodiscard]] bool is_constant(std::uint32_t v) const noexcept { return f_.values_[v].kind == value_kind::constant; }
  [[nodiscard]] bool same(std::uint32_t a, std::uint32_t b) const noexcept {
    return a == b || (is_constant(a) && is_constant(b) && f_.values_[a].of == f_.values_[b].of &&
                      f_.constants_[f_.values_[a].definition] == f_.constants_[f_.values_[b].definition]);
  }

  /** @brief A block that is always given the same value, or its own, needs no parameter for it. */
  [[nodiscard]] reloco::result<void> try_leave_out() noexcept {
    RELOCO_RETURN_IF_ERROR(replaced_.try_resize(f_.values_.size(), none));
    RELOCO_RETURN_IF_ERROR(need_of_.try_resize(f_.values_.size(), none));
    for (std::uint32_t n = 0; n < needs_.size(); ++n) {
      need_of_[table_.cells[needs_[n].cell].entered] = n;
    }
    for (std::uint32_t k = 0; k < arguments_.size(); ++k) {
      const std::uint32_t giver = need_of_[arguments_[k].of];
      if (giver != none) {
        append_users(giver, k, k);
      }
    }
    for (auto n = static_cast<std::uint32_t>(needs_.size()); n-- > 0U;) {
      RELOCO_RETURN_IF_ERROR(try_push(n));
    }
    while (!stack_.empty()) {
      const std::uint32_t n = stack_[stack_.size() - 1U];
      stack_.truncate(stack_.size() - 1U);
      needs_[n].waits = false;
      RELOCO_RETURN_IF_ERROR(try_leave_out(n));
    }
    return {};
  }

  void append_users(std::uint32_t n, std::uint32_t first, std::uint32_t last) noexcept {
    if (needs_[n].last_user == none) {
      needs_[n].first_user = first;
    } else {
      arguments_[needs_[n].last_user].next = first;
    }
    needs_[n].last_user = last;
  }

  [[nodiscard]] reloco::result<void> try_push(std::uint32_t n) noexcept {
    if (needs_[n].waits) {
      return {};
    }
    needs_[n].waits = true;
    return stack_.try_push_back(n);
  }

  [[nodiscard]] reloco::result<void> try_leave_out(std::uint32_t n) noexcept {
    const need each = needs_[n];
    const variable_cell cell = table_.cells[each.cell];
    if (replaced_[cell.entered] != none) {
      return {};
    }
    std::uint32_t only = none;
    for (std::uint32_t k = 0; k < each.count; ++k) {
      const std::uint32_t given = final_of(arguments_[std::size_t{each.first} + k].of);
      if (given == cell.entered) {
        continue;
      }
      if (only != none && !same(only, given)) {
        return {};
      }
      only = given;
    }
    if (only == none) { // nothing gets there
      const value zero = RELOCO_TRY(f_.try_add_constant(table_.types[cell.of], 0));
      only = zero.index;
    } else if (f_.blocks_[cell.in].kind != block_kind::normal && !is_constant(only)) {
      return {}; // such a block only uses what it is given
    }
    replaced_[cell.entered] = only;
    for (std::uint32_t k = each.first_user; k != none; k = arguments_[k].next) {
      RELOCO_RETURN_IF_ERROR(try_push(arguments_[k].to));
    }
    const std::uint32_t giver = only < need_of_.size() ? need_of_[only] : none;
    if (giver != none && each.first_user != none) {
      append_users(giver, each.first_user, each.last_user);
    }
    return {};
  }

  /** @brief Gives blocks their old and new parameters as new values, since those of a block are consecutive. */
  [[nodiscard]] reloco::result<void> try_add_parameters() noexcept {
    RELOCO_RETURN_IF_ERROR(first_kept_.try_resize(f_.blocks_.size(), none));
    RELOCO_RETURN_IF_ERROR(last_kept_.try_resize(f_.blocks_.size(), none));
    for (std::uint32_t n = 0; n < needs_.size(); ++n) {
      const variable_cell cell = table_.cells[needs_[n].cell];
      if (replaced_[cell.entered] != none) {
        continue;
      }
      const std::uint32_t before = last_kept_[cell.in];
      if (before == none) {
        first_kept_[cell.in] = n;
      } else {
        needs_[before].next_kept = n;
      }
      last_kept_[cell.in] = n;
    }
    for (std::uint32_t b = 0; b < f_.blocks_.size(); ++b) {
      if (first_kept_[b] != none) {
        RELOCO_RETURN_IF_ERROR(try_add_parameters(b));
      }
    }
    return {};
  }

  [[nodiscard]] reloco::result<void> try_add_parameters(std::uint32_t b) noexcept {
    block_info info = f_.blocks_[b];
    const std::uint32_t old_count = info.shape.parameter_count;
    const std::uint32_t old_first = info.first_parameter;
    info.first_parameter = static_cast<std::uint32_t>(f_.values_.size());
    types_.clear();
    for (std::uint32_t k = 0; k < old_count; ++k) {
      RELOCO_RETURN_IF_ERROR(try_replace(old_first + k, b));
    }
    for (std::uint32_t n = first_kept_[b]; n != none; n = needs_[n].next_kept) {
      RELOCO_RETURN_IF_ERROR(try_replace(table_.cells[needs_[n].cell].entered, b));
    }
    const std::size_t given = std::size_t{info.shape.first} + old_count;
    const reloco::array<type, 1> results{{info.shape.result_count > 0U ? m_.types_[given] : type::i32}};
    const auto shape =
        m_.try_add_signature(types_, reloco::span<const type>(results).subspan(0, info.shape.result_count));
    if (!shape) {
      if (shape.error() == reloco::error::invalid_argument) {
        return fail("a block needs too many parameters for its variables", b);
      }
      return reloco::unexpected(shape.error());
    }
    info.shape = shape.value();
    f_.blocks_[b] = info;
    return {};
  }

  /** @brief Makes a new parameter of @p b that takes the place of the value @p v. */
  [[nodiscard]] reloco::result<void> try_replace(std::uint32_t v, std::uint32_t b) noexcept {
    const type t = f_.values_[v].of;
    replaced_[v] = static_cast<std::uint32_t>(f_.values_.size());
    RELOCO_RETURN_IF_ERROR(types_.try_push_back(t));
    return f_.try_add_value(value_kind::parameter, t, b);
  }

  /** @brief The operands of the instruction @p i with the final values, and with those for the new parameters. */
  [[nodiscard]] reloco::result<void> try_rewrite(std::uint32_t i) noexcept {
    instruction in = f_.instructions_[i];
    bool grows = false;
    visit_operand_places(
        f_.operands(in), in,
        [&](std::size_t at) {
          const std::size_t place = std::size_t{in.first_operand} + at;
          f_.operands_[place] = final_of(f_.operands_[place]);
        },
        [&](std::size_t at) { grows = grows || first_kept_[f_.operands(in)[at]] != none; });
    if (!grows) {
      return {};
    }
    words_.clear();
    std::size_t copied = 0;
    reloco::result<void> added;
    visit_operand_places(
        f_.operands(in), in, [](std::size_t) {},
        [&](std::size_t at) {
          if (added) {
            added = try_copy_target(i, at, copied);
          }
        });
    RELOCO_RETURN_IF_ERROR(added);
    RELOCO_RETURN_IF_ERROR(try_copy(in, copied, in.operand_count));
    if (words_.size() > 0xFFFFU) {
      return fail("too many operands", in.parent);
    }
    in.first_operand = static_cast<std::uint32_t>(f_.operands_.size());
    in.operand_count = static_cast<std::uint16_t>(words_.size());
    RELOCO_RETURN_IF_ERROR(f_.operands_.try_append(reloco::span<const std::uint32_t>(words_)));
    f_.instructions_[i] = in;
    return {};
  }

  [[nodiscard]] reloco::result<void> try_copy(const instruction &in, std::size_t from, std::size_t to) noexcept {
    return words_.try_append(f_.operands(in).subspan(from, to - from));
  }

  /** @brief Copies the operands of the instruction @p i from @p copied on, up to the arguments of the target @p at, and
   * adds some to those. */
  [[nodiscard]] reloco::result<void> try_copy_target(std::uint32_t i, std::size_t at, std::size_t &copied) noexcept {
    const instruction in = f_.instructions_[i];
    const std::uint32_t to = f_.operands(in)[at];
    const std::size_t end = at + 2U + f_.operands(in)[at + 1U];
    const std::size_t counted = words_.size() + (at + 1U - copied);
    RELOCO_RETURN_IF_ERROR(try_copy(in, copied, end));
    copied = end;
    for (std::uint32_t n = first_kept_[to]; n != none; n = needs_[n].next_kept) {
      const variable_cell cell = table_.cells[needs_[n].cell];
      const std::uint32_t given = RELOCO_TRY(try_value_at(in.parent, cell.of, i, cell.read_in));
      const std::uint32_t passed = final_of(given);
      RELOCO_RETURN_IF_ERROR(words_.try_push_back(passed));
      ++words_[counted];
    }
    return {};
  }

  module &m_;
  function &f_;
  variable_table &table_;
  bool failed_ = false; ///< With `problem_`, not for a lack of memory.
  problem problem_{};
  reloco::vector<variable_set> sorted_;
  reloco::vector<edge> edges_;
  reloco::vector<std::uint32_t> last_in_; ///< By block, of the list of edges to it.
  reloco::vector<bool> is_reached_;       ///< By block.
  reloco::vector<need> needs_;
  reloco::vector<argument> arguments_;
  reloco::vector<std::uint32_t> replaced_; ///< By value: what to use instead.
  reloco::vector<std::uint32_t> need_of_;  ///< By value: which need it stands for.
  reloco::vector<std::uint32_t> stack_;
  reloco::vector<std::uint32_t> first_kept_; ///< By block, of the list of needs that become parameters.
  reloco::vector<std::uint32_t> last_kept_;
  reloco::vector<type> types_;
  reloco::vector<std::uint32_t> words_;
};

[[nodiscard]] inline reloco::expected<void, problem> try_resolve_variables(module &m, std::uint32_t body) noexcept {
  variable_resolver work(m, body);
  return work.try_run();
}

} // namespace detail
