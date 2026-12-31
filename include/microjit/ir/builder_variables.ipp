// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file builder_variables.ipp
 * @brief How `builder::finish` turns variables into parameters of blocks. `builder.hpp` includes this inside
 * `namespace microjit::ir`.
 *
 * It follows Braun et al., "Simple and Efficient Construction of Static Single Assignment Form", but works once all
 * blocks are there. So nobody has to tell when all the ways to a block are known.
 *
 * A variable with a home is like that memory. Where something may have written it, it becomes the result of a load
 * after that, but only if it is needed. Where something may read it, and it may have been set since it was last the
 * same in memory, there is a store before that.
 */

namespace detail {

/** @brief Some of the homes of a function. */
class home_set {
public:
  constexpr void add(std::size_t home) noexcept { words_[home / 64U] |= std::uint64_t{1} << home % 64U; }
  [[nodiscard]] constexpr bool contains(std::size_t home) const noexcept {
    return ((words_[home / 64U] >> home % 64U) & 1U) != 0U;
  }
  [[nodiscard]] constexpr bool empty() const noexcept {
    std::uint64_t all = 0;
    for (const std::uint64_t w : words_) {
      all |= w;
    }
    return all == 0U;
  }
  [[nodiscard]] friend constexpr home_set operator|(home_set a, home_set b) noexcept {
    for (std::size_t i = 0; i < count; ++i) {
      a.words_[i] |= b.words_[i];
    }
    return a;
  }
  [[nodiscard]] friend constexpr home_set operator&(home_set a, home_set b) noexcept {
    for (std::size_t i = 0; i < count; ++i) {
      a.words_[i] &= b.words_[i];
    }
    return a;
  }
  /** @brief Those of @p a that are not in @p b. */
  [[nodiscard]] friend constexpr home_set operator-(home_set a, home_set b) noexcept {
    for (std::size_t i = 0; i < count; ++i) {
      a.words_[i] &= ~b.words_[i];
    }
    return a;
  }
  [[nodiscard]] friend constexpr bool operator==(home_set a, home_set b) noexcept {
    return (a - b).empty() && (b - a).empty();
  }

private:
  static constexpr std::size_t count = 4;
  reloco::array<std::uint64_t, count> words_{};
};

/** @brief Works on one function, whose blocks are all there. */
class RELOCO_OWNER variable_resolver {
public:
  static constexpr std::uint32_t none = handle<void>::none;

  variable_resolver(module &m RELOCO_LIFETIMEBOUND, std::uint32_t body) noexcept
      : m_(m), f_(m.functions_[body]), table_(f_.variables_), sorted_(m.alloc_), lost_(m.alloc_),
        slow_writes_(m.alloc_), entered_(m.alloc_), waits_(m.alloc_), first_set_(m.alloc_), sets_in_(m.alloc_),
        at_start_(m.alloc_), before_(m.alloc_), after_(m.alloc_), edges_(m.alloc_), last_in_(m.alloc_),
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

  /** @brief At a place in the code: homes whose variable may be in a value already, and those where that value may not
   * be in memory yet, which are some of the others. */
  struct home_state {
    home_set known{};
    home_set changed{};
  };
  /** @brief What an instruction may do with homes. */
  struct home_effects {
    home_set reads{};
    home_set writes{};
  };

  [[nodiscard]] bool has_homes() const noexcept { return !table_.homes.empty(); }

  [[nodiscard]] reloco::result<void> try_steps() noexcept {
    for (std::uint32_t c = 0; c < table_.cells.size(); ++c) {
      if (table_.cells[c].entered != none) {
        RELOCO_RETURN_IF_ERROR(try_add_need(c));
      }
    }
    RELOCO_RETURN_IF_ERROR(try_find_edges());
    if (has_homes()) {
      RELOCO_RETURN_IF_ERROR(try_follow_homes());
    }
    RELOCO_RETURN_IF_ERROR(try_sort_sets());
    if (has_homes()) {
      RELOCO_RETURN_IF_ERROR(try_answer_reads());
      RELOCO_RETURN_IF_ERROR(try_write_back());
    }
    RELOCO_RETURN_IF_ERROR(try_find_needs());
    RELOCO_RETURN_IF_ERROR(try_leave_out());
    RELOCO_RETURN_IF_ERROR(try_add_parameters());
    for (std::uint32_t i = 0; i < f_.instructions_.size(); ++i) {
      RELOCO_RETURN_IF_ERROR(try_rewrite(i));
    }
    return f_.instructions_.size() > old_count_ ? try_put_in_place() : reloco::result<void>();
  }

  [[nodiscard]] reloco::unexpected<reloco::error> fail(const char *RELOCO_STATIC_STR message,
                                                       std::uint32_t b) noexcept {
    failed_ = true;
    problem_ = problem{reloco::error::invalid_argument, message, b, none};
    return reloco::unexpected(reloco::error::invalid_argument);
  }

  /** @brief Those of each cell together, still in the order of their places. */
  [[nodiscard]] reloco::result<void> try_sort_sets() noexcept {
    reloco::vector<variable_set> all(m_.alloc_);
    RELOCO_RETURN_IF_ERROR(try_merge(all));
    for (std::size_t i = 0; i < all.size(); ++i) {
      ++table_.cells[all[i].cell].set_count;
    }
    std::uint32_t first = 0;
    for (std::size_t c = 0; c < table_.cells.size(); ++c) {
      table_.cells[c].first_set = first;
      first += table_.cells[c].set_count;
      table_.cells[c].set_count = 0;
    }
    RELOCO_RETURN_IF_ERROR(sorted_.try_resize(all.size(), variable_set{}));
    for (std::size_t i = 0; i < all.size(); ++i) {
      const variable_set each = all[i];
      const variable_cell cell = table_.cells[each.cell];
      sorted_[std::size_t{cell.first_set} + cell.set_count] = each;
      ++table_.cells[each.cell].set_count;
    }
    return {};
  }

  /** @brief The sets and `lost_`, of which each is before the sets at the same place: they came after the instruction.
   */
  [[nodiscard]] reloco::result<void> try_merge(reloco::vector<variable_set> &all) const noexcept {
    std::size_t next = 0;
    for (std::size_t i = 0; i <= table_.sets.size(); ++i) {
      const bool last = i == table_.sets.size();
      for (; next < lost_.size() && (last || lost_[next].at <= table_.sets[i].at); ++next) {
        RELOCO_RETURN_IF_ERROR(all.try_push_back(lost_[next]));
      }
      if (!last) {
        RELOCO_RETURN_IF_ERROR(all.try_push_back(table_.sets[i]));
      }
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
    return first > 0U ? try_value_of(std::size_t{cell.first_set} + first - 1U) : try_entered(c, read_in);
  }

  /** @brief What the variable is once `sorted_[k]` has happened. */
  [[nodiscard]] reloco::result<std::uint32_t> try_value_of(std::size_t k) noexcept {
    if (sorted_[k].to == none) {
      const variable_cell cell = table_.cells[sorted_[k].cell];
      const std::uint32_t after = sorted_[k].at - 1U;
      const std::uint32_t loaded = RELOCO_TRY(try_load(cell, after_[after]));
      after_[after] = f_.values_[loaded].definition;
      sorted_[k].to = loaded;
    }
    return sorted_[k].to;
  }

  /** @brief The value at the start of the block of the cell @p c. */
  [[nodiscard]] reloco::result<std::uint32_t> try_entered(std::uint32_t c, std::uint32_t read_in) noexcept {
    const variable_cell cell = table_.cells[c];
    if (cell.entered != none) {
      return cell.entered;
    }
    if (!is_reached_[cell.in]) {
      const value zero = RELOCO_TRY(f_.try_add_constant(table_.types[cell.of], 0));
      return zero.index;
    }
    if (is_too_large(m_, f_)) {
      return fail("the function is too large", cell.in);
    }
    const std::uint32_t home = table_.home_of[cell.of];
    if (home != none && !entered_[cell.in].known.contains(home)) {
      // No way here has it in a value, so it is in memory.
      const std::uint32_t loaded = RELOCO_TRY(try_load(cell, at_start_[cell.in]));
      at_start_[cell.in] = f_.values_[loaded].definition;
      table_.cells[c].entered = loaded;
      return loaded;
    }
    const auto entered = static_cast<std::uint32_t>(f_.values_.size());
    RELOCO_RETURN_IF_ERROR(f_.try_add_value(value_kind::parameter, table_.types[cell.of], cell.in));
    table_.cells[c].entered = entered;
    table_.cells[c].read_in = read_in;
    RELOCO_RETURN_IF_ERROR(try_add_need(c));
    return entered;
  }

  // Variables with a home. New instructions are after all others at first, in lists that say where they belong.

  /** @brief A new instruction for the home of @p cell, followed by @p next in its list. Gives its index. */
  [[nodiscard]] reloco::result<std::uint32_t> try_access(opcode op, const variable_cell &cell, std::uint32_t stored,
                                                         std::uint32_t next) noexcept {
    if (f_.instructions_.size() >= m_.most_.instructions || f_.operands_.size() >= (1U << 30U)) {
      return fail("the function is too large", cell.in);
    }
    const variable_home home = table_.homes[table_.home_of[cell.of]];
    instruction in;
    in.op = op;
    in.of = home.at.of;
    in.flags = home.flags;
    in.first_operand = static_cast<std::uint32_t>(f_.operands_.size());
    in.first_result = static_cast<std::uint32_t>(f_.values_.size());
    in.parent = cell.in;
    in.next = next;
    RELOCO_RETURN_IF_ERROR(f_.try_add_operand(home.at.where));
    RELOCO_RETURN_IF_ERROR(f_.try_add_operand(static_cast<std::uint32_t>(home.at.offset)));
    if (op == opcode::store) {
      RELOCO_RETURN_IF_ERROR(f_.try_add_operand(stored));
    }
    RELOCO_RETURN_IF_ERROR(f_.try_add_operand(home.at.base));
    in.operand_count = static_cast<std::uint16_t>(f_.operands_.size() - in.first_operand);
    in.result_count = op == opcode::load ? 1U : 0U;
    const auto index = static_cast<std::uint32_t>(f_.instructions_.size());
    RELOCO_RETURN_IF_ERROR(f_.instructions_.try_push_back(in));
    return index;
  }
  [[nodiscard]] reloco::result<std::uint32_t> try_load(const variable_cell &cell, std::uint32_t next) noexcept {
    const std::uint32_t index = RELOCO_TRY(try_access(opcode::load, cell, none, next));
    const auto loaded = static_cast<std::uint32_t>(f_.values_.size());
    RELOCO_RETURN_IF_ERROR(f_.try_add_value(value_kind::result, table_.types[cell.of], index));
    return loaded;
  }

  [[nodiscard]] home_set homes_in(std::uint64_t regions) const noexcept {
    home_set found;
    for (std::size_t h = 0; regions != 0U && h < table_.homes.size(); ++h) {
      if (((regions >> table_.homes[h].at.where) & 1U) != 0U) {
        found.add(h);
      }
    }
    return found;
  }
  [[nodiscard]] home_set homes_at(const cell &accessed) const noexcept {
    home_set found;
    for (std::size_t h = 0; ((home_regions_ >> accessed.where) & 1U) != 0U && h < table_.homes.size(); ++h) {
      if (may_touch(table_.homes[h].at, accessed)) {
        found.add(h);
      }
    }
    return found;
  }

  [[nodiscard]] home_effects effects_of(const instruction &in) const noexcept {
    home_effects found;
    if (is_call(in.op)) {
      const effects touched = m_.symbols_[f_.operands(in)[0]].touches;
      found.reads = homes_in(touched.reads & home_regions_);
      found.writes = homes_in(touched.writes & home_regions_);
    } else if (in.op == opcode::load || in.op == opcode::atomic_load) {
      found.reads = homes_at(cell_of(f_, in));
    } else if (is_atomic(in.op)) {
      found.writes = homes_at(cell_of(f_, in)); // which also stores them before
    } else if (in.op == opcode::store) {
      found.writes = homes_at(cell_of(f_, in));
    } else if (in.op == opcode::resume) {
      found.reads = slow_writes_[in.parent]; // the others are still known where it goes on
    } else if (in.op == opcode::ret || in.op == opcode::trap || is_tail_call(in.op)) {
      found.reads = homes_in(home_regions_);
    }
    if (in.op == opcode::detour || in.flags.contains(attribute::has_slow)) {
      visit_operands(
          f_, in, [](value) {}, [&](block to, std::uint32_t) { found.writes = found.writes | slow_writes_[to.index]; });
    }
    return found;
  }

  /** @brief Finds the state at the start of each block, and where the memory may become another. */
  [[nodiscard]] reloco::result<void> try_follow_homes() noexcept {
    for (std::size_t h = 0; h < table_.homes.size(); ++h) {
      home_regions_ |= std::uint64_t{1} << table_.homes[h].at.where;
    }
    const std::size_t blocks = f_.blocks_.size();
    RELOCO_RETURN_IF_ERROR(slow_writes_.try_resize(blocks, home_set{}));
    RELOCO_RETURN_IF_ERROR(entered_.try_resize(blocks, home_state{}));
    RELOCO_RETURN_IF_ERROR(at_start_.try_resize(blocks, none));
    RELOCO_RETURN_IF_ERROR(before_.try_resize(f_.instructions_.size(), none));
    RELOCO_RETURN_IF_ERROR(after_.try_resize(f_.instructions_.size(), none));
    old_count_ = f_.instructions_.size();
    RELOCO_RETURN_IF_ERROR(try_list_sets());
    for (std::uint32_t b = 0; b < blocks; ++b) {
      if (f_.blocks_[b].kind == block_kind::slow) {
        slow_writes_[b] = written_in(b);
      }
    }
    RELOCO_RETURN_IF_ERROR(try_meet());
    for (std::uint32_t i = 0; i < old_count_; ++i) {
      const instruction in = f_.instructions_[i];
      const home_set lost = is_reached_[in.parent] ? effects_of(in).writes : home_set{};
      for (std::size_t h = 0; !lost.empty() && h < table_.homes.size(); ++h) {
        if (lost.contains(h)) {
          if (lost_.size() / 8U >= m_.most_.instructions) {
            return fail("the function is too large", in.parent);
          }
          const std::uint32_t c = RELOCO_TRY(table_.try_cell(in.parent, table_.homes[h].of));
          RELOCO_RETURN_IF_ERROR(lost_.try_push_back(variable_set{c, i + 1U, none, false}));
        }
      }
    }
    return {};
  }

  /** @brief Lists the sets and reads of homes by block. */
  [[nodiscard]] reloco::result<void> try_list_sets() noexcept {
    RELOCO_RETURN_IF_ERROR(first_set_.try_resize(f_.blocks_.size() + 1U, 0U));
    for (std::size_t i = 0; i < table_.sets.size(); ++i) {
      ++first_set_[std::size_t{table_.cells[table_.sets[i].cell].in} + 1U];
    }
    for (std::size_t b = 1; b < first_set_.size(); ++b) {
      first_set_[b] += first_set_[b - 1U];
    }
    RELOCO_RETURN_IF_ERROR(sets_in_.try_resize(table_.sets.size(), 0U));
    for (auto i = static_cast<std::uint32_t>(table_.sets.size()); i-- > 0U;) {
      const std::size_t end = std::size_t{table_.cells[table_.sets[i].cell].in} + 1U;
      --first_set_[end];
      sets_in_[first_set_[end]] = i;
    }
    // Each has become the start of the block before it.
    for (std::size_t b = 1; b < first_set_.size(); ++b) {
      first_set_[b - 1U] = first_set_[b];
    }
    first_set_[f_.blocks_.size()] = static_cast<std::uint32_t>(table_.sets.size());
    return {};
  }

  [[nodiscard]] home_set written_in(std::uint32_t b) const noexcept {
    home_set written;
    for (std::uint32_t k = first_set_[b]; k < first_set_[std::size_t{b} + 1U]; ++k) {
      const variable_set each = table_.sets[sets_in_[k]];
      const std::uint32_t home = table_.home_of[table_.cells[each.cell].of];
      if (home != none && !each.is_read) {
        written.add(home);
      }
    }
    for (std::uint32_t i = f_.blocks_[b].first; i != none; i = f_.instructions_[i].next) {
      written = written | effects_of(f_.instructions_[i]).writes;
    }
    return written;
  }

  /** @brief Follows @p b from its start. Calls @p reached with each instruction, the state there once homes have been
   * stored, and the homes that are stored before it. */
  template <class Reached> void follow(std::uint32_t b, Reached &&reached) const noexcept {
    home_state now = entered_[b];
    std::uint32_t k = first_set_[b];
    for (std::uint32_t i = f_.blocks_[b].first; i != none; i = f_.instructions_[i].next) {
      for (; k < first_set_[std::size_t{b} + 1U] && table_.sets[sets_in_[k]].at <= i; ++k) {
        const variable_set each = table_.sets[sets_in_[k]];
        const std::uint32_t home = table_.home_of[table_.cells[each.cell].of];
        if (home != none) {
          now.known.add(home);
        }
        if (home != none && !each.is_read) {
          now.changed.add(home);
        }
      }
      const home_effects done = effects_of(f_.instructions_[i]);
      const home_set stored = now.changed & (done.reads | done.writes);
      now.changed = now.changed - stored;
      reached(i, now, stored);
      now.known = now.known - done.writes;
    }
  }

  /** @brief Goes on until the states at the starts of all blocks have what comes from any way there. */
  [[nodiscard]] reloco::result<void> try_meet() noexcept {
    RELOCO_RETURN_IF_ERROR(waits_.try_resize(f_.blocks_.size(), false));
    for (auto b = static_cast<std::uint32_t>(f_.blocks_.size()); b-- > 0U;) {
      if (is_reached_[b]) {
        waits_[b] = true;
        RELOCO_RETURN_IF_ERROR(stack_.try_push_back(b));
      }
    }
    while (!stack_.empty()) {
      const std::uint32_t b = stack_[stack_.size() - 1U];
      stack_.truncate(stack_.size() - 1U);
      waits_[b] = false;
      reloco::result<void> added;
      follow(b, [&](std::uint32_t i, const home_state &now, const home_set &) {
        visit_operands(
            f_, f_.instructions_[i], [](value) {},
            [&](block to, std::uint32_t) {
              if (added) {
                added = try_meet(to.index, now);
              }
            });
      });
      RELOCO_RETURN_IF_ERROR(added);
    }
    return {};
  }
  /** @brief Adds @p now, from one way to the block @p to, to its state. */
  [[nodiscard]] reloco::result<void> try_meet(std::uint32_t to, const home_state &now) noexcept {
    const home_state before = entered_[to];
    const home_state after{before.known | now.known, before.changed | now.changed};
    if (before.known == after.known && before.changed == after.changed) {
      return {};
    }
    entered_[to] = after;
    if (waits_[to]) {
      return {};
    }
    waits_[to] = true;
    return stack_.try_push_back(to);
  }

  /** @brief A read is what the variable was just before it. */
  [[nodiscard]] reloco::result<void> try_answer_reads() noexcept {
    RELOCO_RETURN_IF_ERROR(replaced_.try_resize(f_.values_.size(), none));
    for (std::size_t k = 0; k < sorted_.size(); ++k) {
      const variable_set each = sorted_[k];
      if (each.is_read) {
        const variable_cell cell = table_.cells[each.cell];
        const std::uint32_t found =
            RELOCO_TRY(k > cell.first_set ? try_value_of(k - 1U) : try_entered(each.cell, cell.in));
        replaced_[each.to] = found;
      }
    }
    return {};
  }

  [[nodiscard]] reloco::result<void> try_write_back() noexcept {
    for (std::uint32_t b = 0; b < f_.blocks_.size(); ++b) {
      reloco::result<void> done;
      if (is_reached_[b]) {
        follow(b, [&](std::uint32_t i, const home_state &, const home_set &stored) {
          for (std::size_t h = 0; done && !stored.empty() && h < table_.homes.size(); ++h) {
            if (stored.contains(h)) {
              done = try_store(b, i, table_.homes[h].of);
            }
          }
        });
      }
      RELOCO_RETURN_IF_ERROR(done);
    }
    return {};
  }
  [[nodiscard]] reloco::result<void> try_store(std::uint32_t b, std::uint32_t i, std::uint32_t v) noexcept {
    const std::uint32_t stored = RELOCO_TRY(try_value_at(b, v, i, b));
    const std::uint32_t c = RELOCO_TRY(table_.try_cell(b, v));
    const variable_cell cell = table_.cells[c];
    before_[i] = RELOCO_TRY(try_access(opcode::store, cell, stored, before_[i]));
    return {};
  }

  /** @brief Makes the order of the instructions that of the code, since a later one has a greater index. */
  [[nodiscard]] reloco::result<void> try_put_in_place() noexcept {
    reloco::vector<instruction> made(m_.alloc_);
    RELOCO_RETURN_IF_ERROR(made.try_reserve(f_.instructions_.size()));
    for (std::uint32_t b = 0; b < f_.blocks_.size(); ++b) {
      const std::size_t first = made.size();
      RELOCO_RETURN_IF_ERROR(try_move_list(made, at_start_[b]));
      std::uint32_t next = none;
      for (std::uint32_t i = f_.blocks_[b].first; i != none; i = next) {
        next = f_.instructions_[i].next;
        RELOCO_RETURN_IF_ERROR(try_move_list(made, before_[i]));
        RELOCO_RETURN_IF_ERROR(try_move(made, i));
        RELOCO_RETURN_IF_ERROR(try_move_list(made, after_[i]));
      }
      if (made.size() > first) {
        made[made.size() - 1U].next = none;
        f_.blocks_[b].first = static_cast<std::uint32_t>(first);
        f_.blocks_[b].last = static_cast<std::uint32_t>(made.size() - 1U);
      }
    }
    f_.instructions_ = std::move(made);
    return {};
  }
  [[nodiscard]] reloco::result<void> try_move_list(reloco::vector<instruction> &made, std::uint32_t i) noexcept {
    while (i != none) {
      const std::uint32_t next = f_.instructions_[i].next;
      RELOCO_RETURN_IF_ERROR(try_move(made, i));
      i = next;
    }
    return {};
  }
  [[nodiscard]] reloco::result<void> try_move(reloco::vector<instruction> &made, std::uint32_t i) noexcept {
    const auto index = static_cast<std::uint32_t>(made.size());
    instruction in = f_.instructions_[i];
    in.next = index + 1U;
    for (std::uint32_t k = 0; k < in.result_count; ++k) {
      f_.values_[std::size_t{in.first_result} + k].definition = index;
    }
    return made.try_push_back(in);
  }

  // All variables.

  [[nodiscard]] reloco::result<void> try_add_need(std::uint32_t cell) noexcept {
    need added;
    added.cell = cell;
    return needs_.try_push_back(added);
  }

  /** @brief Goes back from each `get` until the ways to it have all set the variable. */
  [[nodiscard]] reloco::result<void> try_find_needs() noexcept {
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
      const std::uint32_t given = final_of(arguments_[k].of);
      const std::uint32_t giver = need_of_[given];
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
    const reloco::array<type, 2> results = detail::results_of(m_, info.shape);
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
  reloco::vector<variable_set> sorted_; ///< One without a value is where a home may have been written.
  reloco::vector<variable_set> lost_;   ///< Those before they are among the others.
  std::uint64_t home_regions_ = 0;
  std::size_t old_count_ = ~std::size_t{0}; ///< Of instructions, before any were added.
  reloco::vector<home_set> slow_writes_;    ///< By block.
  reloco::vector<home_state> entered_;      ///< The same.
  reloco::vector<bool> waits_;              ///< The same: whether it is in `stack_`.
  reloco::vector<std::uint32_t> first_set_; ///< The same, of `sets_in_`.
  reloco::vector<std::uint32_t> sets_in_;   ///< The sets, by block.
  reloco::vector<std::uint32_t> at_start_;  ///< By block, the first of a list of new instructions.
  reloco::vector<std::uint32_t> before_;    ///< The same by instruction.
  reloco::vector<std::uint32_t> after_;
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
