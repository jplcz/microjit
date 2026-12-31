// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file optimizer_loops.ipp
 * @brief The part of the optimizer that is about memory and loops; `optimizer.hpp` includes it before the rest.
 */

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

/** @brief What the load or store @p in accesses. */
[[nodiscard]] inline cell cell_of(const function &f, const instruction &in) noexcept {
  const reloco::span<const std::uint32_t> words = f.operands(in);
  return cell{words[0], words[in.op == opcode::load ? 2U : 3U], static_cast<std::int32_t>(words[1]), in.of,
              in.flags & (attribute::little | attribute::big)};
}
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

/** @brief The regions of @p m that are of the kind @p k, one bit each. */
[[nodiscard]] inline std::uint64_t regions_of(const module &m, region_kind k) noexcept {
  std::uint64_t found = 0;
  for (std::uint32_t r = 0; r < m.regions().size(); ++r) {
    found |= m.regions()[r].kind == k ? std::uint64_t{1} << r : 0U;
  }
  return found;
}

/** @brief The regions that @p in may write itself, without its slow block. */
[[nodiscard]] inline std::uint64_t writes_of(const module &m, const function &f, const instruction &in,
                                             std::uint64_t read_only) noexcept {
  if (in.op == opcode::store) {
    return std::uint64_t{1} << f.operands(in)[0];
  }
  return in.op == opcode::call ? m.symbols()[f.operands(in)[0]].touches.writes & ~read_only : 0U;
}

/** @brief Which operand of @p in its first target is, if it has targets. */
[[nodiscard]] constexpr std::size_t first_target(const instruction &in) noexcept {
  switch (in.op) {
  case opcode::load:
    return 4;
  case opcode::store:
    return 5;
  case opcode::detour:
    return 2;
  case opcode::br:
    return 0;
  default:
    return 1;
  }
}
[[nodiscard]] constexpr bool has_targets(const instruction &in) noexcept {
  return in.flags.contains(attribute::has_slow) || in.op == opcode::detour || in.op == opcode::guard ||
         in.op == opcode::br || in.op == opcode::br_if || in.op == opcode::switch_;
}

/** @brief The loops of a function and how they are nested. A loop has the number of its header, a block. */
class RELOCO_OWNER loop_tree {
public:
  static constexpr std::uint32_t none = handle<void>::none;

  explicit loop_tree(reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : place_(alloc), parent_(alloc), root_(alloc), size_(alloc), number_(alloc), by_number_(alloc), header_(alloc),
        writes_(alloc), last_edge_(alloc), edges_(alloc), stack_(alloc) {}

  /** @brief @p tree is that of @p f. Only blocks in @p reached count. */
  [[nodiscard]] reloco::result<void> try_compute(const function &f, const dominators &tree,
                                                 reloco::span<const bool> reached) noexcept {
    const std::size_t count = f.blocks().size();
    any_ = false;
    regular_ = true;
    RELOCO_RETURN_IF_ERROR(try_fill(place_, count, none));
    RELOCO_RETURN_IF_ERROR(try_fill(parent_, count, none));
    RELOCO_RETURN_IF_ERROR(try_fill(size_, count, 1U));
    RELOCO_RETURN_IF_ERROR(try_fill(number_, count, none));
    RELOCO_RETURN_IF_ERROR(try_fill(last_edge_, count, none));
    header_.clear();
    RELOCO_RETURN_IF_ERROR(header_.try_resize(count, false));
    writes_.clear();
    RELOCO_RETURN_IF_ERROR(writes_.try_resize(count, std::uint64_t{0}));
    root_.clear();
    by_number_.clear();
    edges_.clear();
    for (std::uint32_t b = 0; b < count; ++b) {
      RELOCO_RETURN_IF_ERROR(root_.try_push_back(b));
    }
    const reloco::span<const std::uint32_t> layout = tree.layout();
    for (std::uint32_t i = 0; i < layout.size(); ++i) {
      if (reached[layout[i]]) {
        place_[layout[i]] = i;
        RELOCO_RETURN_IF_ERROR(try_add_edges(f, layout[i]));
      }
    }
    for (std::size_t i = layout.size(); i-- > 0U && regular_;) {
      if (reached[layout[i]]) {
        RELOCO_RETURN_IF_ERROR(try_find_loop(tree, layout[i]));
      }
    }
    return regular_ ? try_number(layout) : reloco::result<void>();
  }

  /** @brief No loop can be entered other than through its header. If not, nothing below can be asked. */
  [[nodiscard]] bool regular() const noexcept { return regular_; }
  [[nodiscard]] bool any() const noexcept { return any_; }
  [[nodiscard]] bool is_header(std::uint32_t b) const noexcept { return header_[b]; }
  /** @brief The innermost loop around @p b, other than that of which it is the header. */
  [[nodiscard]] std::uint32_t above(std::uint32_t b) const noexcept { return parent_[b]; }
  /** @brief The innermost loop that @p b belongs to, or `none`. */
  [[nodiscard]] std::uint32_t loop_of(std::uint32_t b) const noexcept { return header_[b] ? b : parent_[b]; }
  /** @brief The block or loop @p b belongs to the loop @p h. */
  [[nodiscard]] bool contains(std::uint32_t h, std::uint32_t b) const noexcept {
    return number_[b] != none && number_[b] >= number_[h] && number_[b] - number_[h] < size_[h];
  }
  /** @brief The blocks of the loop @p h, which is the first. */
  [[nodiscard]] reloco::span<const std::uint32_t> body(std::uint32_t h) const noexcept RELOCO_LIFETIMEBOUND {
    return reloco::span<const std::uint32_t>(by_number_).subspan(number_[h], size_[h]);
  }

  /** @brief @p b may write the regions @p written. Then `finish_writes`. */
  void add_writes(std::uint32_t b, std::uint64_t written) noexcept { writes_[b] |= written; }
  void finish_writes() noexcept {
    for (std::size_t n = by_number_.size(); n-- > 0U;) {
      const std::uint32_t b = by_number_[n];
      if (parent_[b] != none) {
        writes_[parent_[b]] |= writes_[b];
      }
    }
  }
  /** @brief The regions that something in the loop @p h may write. */
  [[nodiscard]] std::uint64_t writes(std::uint32_t h) const noexcept { return writes_[h]; }

private:
  static constexpr std::size_t most_operands = 4096;

  struct edge {
    std::uint32_t from = none;
    std::uint32_t next = none;
  };

  [[nodiscard]] static reloco::result<void> try_fill(reloco::vector<std::uint32_t> &v, std::size_t count,
                                                     std::uint32_t with) noexcept {
    v.clear();
    return v.try_resize(count, with);
  }

  [[nodiscard]] reloco::result<void> try_add_edges(const function &f, std::uint32_t b) noexcept {
    const instruction last = f.instructions()[f.blocks()[b].last];
    if (last.op != opcode::br && last.op != opcode::br_if && last.op != opcode::switch_) {
      return {};
    }
    if (last.operand_count > most_operands) {
      regular_ = false; // with cells passed to each target it might become too long
      return {};
    }
    const std::size_t between = last.op == opcode::switch_ ? 4U : 2U; // with the number of the case
    const reloco::span<const std::uint32_t> words = f.operands(last);
    for (std::size_t at = first_target(last); at < words.size(); at += between + std::size_t{words[at + 1U]}) {
      const std::uint32_t to = words[at];
      RELOCO_RETURN_IF_ERROR(edges_.try_push_back(edge{b, last_edge_[to]}));
      last_edge_[to] = static_cast<std::uint32_t>(edges_.size() - 1U);
    }
    return {};
  }

  /** @brief The outermost loop found so far that contains @p b, or @p b. */
  [[nodiscard]] std::uint32_t top(std::uint32_t b) noexcept {
    while (root_[b] != b) {
      root_[b] = root_[root_[b]];
      b = root_[b];
    }
    return b;
  }

  /** @brief Finds the loop of which @p h is the header. Those inside of it have been found. */
  [[nodiscard]] reloco::result<void> try_find_loop(const dominators &tree, std::uint32_t h) noexcept {
    stack_.clear();
    for (std::uint32_t e = last_edge_[h]; e != none; e = edges_[e].next) {
      const std::uint32_t from = edges_[e].from;
      if (tree.dominates(h, from)) {
        RELOCO_RETURN_IF_ERROR(stack_.try_push_back(from));
      } else if (place_[from] >= place_[h]) {
        regular_ = false;
        return {};
      }
    }
    header_[h] = !stack_.empty();
    any_ = any_ || header_[h];
    while (!stack_.empty()) {
      const std::uint32_t b = top(stack_[stack_.size() - 1U]);
      RELOCO_RETURN_IF_ERROR(stack_.try_pop_back());
      if (b == h) {
        continue;
      }
      root_[b] = h;
      parent_[b] = h;
      for (std::uint32_t e = last_edge_[b]; e != none; e = edges_[e].next) {
        RELOCO_RETURN_IF_ERROR(stack_.try_push_back(edges_[e].from));
      }
    }
    return {};
  }

  /** @brief Numbers the blocks so that those of a loop follow each other. */
  [[nodiscard]] reloco::result<void> try_number(reloco::span<const std::uint32_t> layout) noexcept {
    for (std::size_t i = layout.size(); i-- > 0U;) {
      const std::uint32_t b = layout[i];
      if (parent_[b] != none) {
        size_[parent_[b]] += size_[b];
      }
    }
    std::uint32_t outside = 0;
    RELOCO_RETURN_IF_ERROR(by_number_.try_resize(layout.size(), 0U));
    for (std::size_t i = 0; i < layout.size(); ++i) {
      const std::uint32_t b = layout[i];
      const std::uint32_t h = parent_[b];
      // `place_` is not needed any more: where the next part of a loop starts.
      std::uint32_t &next = h == none ? outside : place_[h];
      number_[b] = next;
      next += size_[b];
      place_[b] = number_[b] + 1U;
      by_number_[number_[b]] = b;
    }
    return {};
  }

  bool any_ = false;
  bool regular_ = true;
  reloco::vector<std::uint32_t> place_;
  reloco::vector<std::uint32_t> parent_;
  reloco::vector<std::uint32_t> root_;
  reloco::vector<std::uint32_t> size_;
  reloco::vector<std::uint32_t> number_;
  reloco::vector<std::uint32_t> by_number_;
  reloco::vector<bool> header_;
  reloco::vector<std::uint64_t> writes_;
  reloco::vector<std::uint32_t> last_edge_;
  reloco::vector<edge> edges_;
  reloco::vector<std::uint32_t> stack_;
};

/**
 * @brief Moves what does not change out of loops, and keeps cells of private regions in values while a loop runs.
 *
 * It first plans, and then writes the function anew. A loop that anything is done for gets a block before its header,
 * the preheader, for what is moved out and for loading the cells. Each block of the loop has the cells that the loop
 * stores as additional parameters. Most of these are of no use, and the next round of the optimizer removes them.
 * Whatever leaves the loop stores the cells: a new block on the way out, or, for guards and slow blocks, a copy of the
 * block they go to, which begins with these stores.
 */
class RELOCO_OWNER loop_optimizer {
public:
  static constexpr std::uint32_t none = handle<void>::none;

  loop_optimizer(module &m RELOCO_LIFETIMEBOUND, const function &f RELOCO_LIFETIMEBOUND,
                 reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : m_(m), f_(f), made_(alloc, f.self()), alloc_(alloc), loops_(alloc), layout_(alloc), slow_writes_(alloc),
        moved_to_(alloc), next_moved_(alloc), first_moved_(alloc), last_moved_(alloc), moved_count_(alloc),
        plan_of_(alloc), plans_(alloc), cells_(alloc), candidates_(alloc), costed_(alloc), at_(alloc), before_(alloc),
        new_values_(alloc), current_(alloc), last_copy_(alloc), copies_(alloc), words_(alloc), ways_(alloc),
        types_(alloc) {}

  /** @brief Makes a better function. Every block of the old one can be reached. False if there is nothing to do. */
  [[nodiscard]] reloco::result<bool> try_run() noexcept {
    dominators tree(alloc_);
    RELOCO_RETURN_IF_ERROR(tree.try_compute(f_));
    reloco::vector<bool> reached(alloc_);
    RELOCO_RETURN_IF_ERROR(reached.try_resize(f_.blocks_.size(), true));
    RELOCO_RETURN_IF_ERROR(loops_.try_compute(f_, tree, reached));
    if (!loops_.regular() || !loops_.any()) {
      return false;
    }
    RELOCO_RETURN_IF_ERROR(layout_.try_append(tree.layout()));
    RELOCO_RETURN_IF_ERROR(try_find_writes());
    RELOCO_RETURN_IF_ERROR(try_plan_moves());
    RELOCO_RETURN_IF_ERROR(try_plan_cells());
    if (!useful_) {
      return false;
    }
    RELOCO_RETURN_IF_ERROR(try_write());
    return true;
  }
  /** @brief The improved function, after `try_run` has given true. */
  [[nodiscard]] function take() noexcept { return std::exchange(made_, function(alloc_, made_.self())); }

private:
  /** @brief The cells that the blocks of one loop have in values. */
  struct plan {
    std::uint32_t header = none;
    std::uint32_t first = 0;  ///< Of its cells in `cells_`: first those that the loop stores.
    std::uint32_t stored = 0; ///< How many these are.
    std::uint32_t count = 0;
  };
  struct kept_cell {
    cell at{};
    attributes flags{};
    bool is_stored = false;
    bool conflicts = false;
    std::uint32_t loaded = none; ///< Its value before the loop.
  };
  /** @brief A copy of an exit or slow block for one plan. */
  struct copy {
    std::uint32_t of = none;
    std::uint32_t plan = none;
    std::uint32_t at = none;   ///< The new block.
    std::uint32_t next = none; ///< Another copy of the same block.
  };

  // Bounds that keep the time linear, and the registers useful.
  static constexpr std::uint32_t deepest = 16;
  static constexpr std::uint32_t most_moved = 16;
  static constexpr std::size_t most_cells = 24;
  static constexpr std::uint32_t most_parameters = 200;

  [[nodiscard]] std::uint32_t word(const instruction &in, std::size_t k) const noexcept {
    return f_.operands_[std::size_t{in.first_operand} + k];
  }
  [[nodiscard]] bool is_normal(std::uint32_t b) const noexcept { return f_.blocks_[b].kind == block_kind::normal; }

  [[nodiscard]] reloco::result<void> try_find_writes() noexcept {
    const std::uint64_t read_only = regions_of(m_, region_kind::read_only);
    RELOCO_RETURN_IF_ERROR(slow_writes_.try_resize(f_.blocks_.size(), std::uint64_t{0}));
    for (std::size_t i = 0; i < f_.instructions_.size(); ++i) {
      const instruction in = f_.instructions_[i];
      slow_writes_[in.parent] |= writes_of(m_, f_, in, read_only);
    }
    for (std::size_t i = 0; i < f_.instructions_.size(); ++i) {
      const instruction in = f_.instructions_[i];
      if (is_normal(in.parent)) {
        const bool slow = in.op == opcode::detour || in.flags.contains(attribute::has_slow);
        const std::uint64_t written = slow_writes_[in.parent] | (slow ? slow_writes_[word(in, first_target(in))] : 0U);
        loops_.add_writes(in.parent, written);
      }
    }
    loops_.finish_writes();
    return {};
  }

  // What to move out of loops.

  /** @brief The innermost loop in which @p v will be defined, or `none`. */
  [[nodiscard]] std::uint32_t loop_of_value(std::uint32_t v) const noexcept {
    const value_info info = f_.values_[v];
    if (info.kind == value_kind::constant) {
      return none;
    }
    if (info.kind == value_kind::parameter) {
      return loops_.loop_of(info.definition);
    }
    const std::uint32_t h = moved_to_[info.definition];
    return h == none ? loops_.loop_of(f_.instructions_[info.definition].parent) : loops_.above(h);
  }
  [[nodiscard]] bool is_outside(std::uint32_t v, std::uint32_t h) const noexcept {
    const std::uint32_t l = loop_of_value(v);
    return l == none || !loops_.contains(h, l);
  }

  void move(std::uint32_t i, std::uint32_t h) noexcept {
    moved_to_[i] = h;
    if (first_moved_[h] == none) {
      first_moved_[h] = i;
    } else {
      next_moved_[last_moved_[h]] = i;
    }
    last_moved_[h] = i;
    useful_ = true;
  }

  [[nodiscard]] reloco::result<void> try_plan_moves() noexcept {
    const std::size_t blocks = f_.blocks_.size();
    RELOCO_RETURN_IF_ERROR(moved_to_.try_resize(f_.instructions_.size(), none));
    RELOCO_RETURN_IF_ERROR(next_moved_.try_resize(f_.instructions_.size(), none));
    RELOCO_RETURN_IF_ERROR(first_moved_.try_resize(blocks, none));
    RELOCO_RETURN_IF_ERROR(last_moved_.try_resize(blocks, none));
    RELOCO_RETURN_IF_ERROR(moved_count_.try_resize(blocks, 0U));
    for (std::size_t n = 0; n < layout_.size(); ++n) {
      const std::uint32_t b = layout_[n];
      const std::uint32_t h = loops_.loop_of(b);
      bool certain = h == b; // what comes now is done whenever the loop is entered, and nothing before it can be seen
      for (std::uint32_t i = f_.blocks_[b].first; h != none && i != none; i = f_.instructions_[i].next) {
        const instruction in = f_.instructions_[i];
        if (in.op < opcode::load) {
          plan_operation(i, in, h);
        } else if (certain) {
          certain = plan_certain(i, in, h);
        }
      }
    }
    return {};
  }

  /** @brief Moves an operation without effects out of all loops that it does not depend on. */
  void plan_operation(std::uint32_t i, const instruction &in, std::uint32_t h) noexcept {
    std::uint32_t best = none;
    for (std::uint32_t depth = 0; h != none && depth < deepest; ++depth, h = loops_.above(h)) {
      bool outside = true;
      for (std::size_t k = 0; outside && k < in.operand_count; ++k) {
        outside = is_outside(word(in, k), h);
      }
      if (!outside) {
        break;
      }
      best = moved_count_[h] < most_moved ? h : best;
    }
    if (best != none) {
      ++moved_count_[best];
      move(i, best);
    }
  }

  /** @brief Moves a load or guard at the start of the loop @p h, if it can. False if nothing after it can be moved. */
  [[nodiscard]] bool plan_certain(std::uint32_t i, const instruction &in, std::uint32_t h) noexcept {
    if (in.op == opcode::load && !in.flags.intersects(attribute::volatile_ | attribute::has_slow)) {
      if (((loops_.writes(h) >> word(in, 0)) & 1U) == 0U && is_outside(word(in, 2), h)) {
        move(i, h);
      }
      return true;
    }
    if (in.op == opcode::guard) {
      bool outside = is_outside(word(in, 0), h);
      for (std::size_t k = 3; outside && k < in.operand_count; ++k) {
        const value_info info = f_.values_[word(in, k)];
        // The preheader has the parameters of the header, too.
        outside = is_outside(word(in, k), h) || (info.kind == value_kind::parameter && info.definition == h);
      }
      if (outside) {
        move(i, h);
      }
      return outside;
    }
    return in.op == opcode::source || (in.op == opcode::call && m_.symbols_[word(in, 0)].touches.pure());
  }

  // Which cells to keep in values.

  [[nodiscard]] reloco::result<void> try_plan_cells() noexcept {
    RELOCO_RETURN_IF_ERROR(plan_of_.try_resize(f_.blocks_.size(), none));
    RELOCO_RETURN_IF_ERROR(costed_.try_resize(f_.blocks_.size(), none));
    const std::uint64_t own = regions_of(m_, region_kind::private_);
    to_copy_ = f_.instructions_.size() + 1024U;
    for (std::size_t n = 0; own != 0U && n < layout_.size(); ++n) {
      const std::uint32_t b = layout_[n];
      const std::uint32_t above = loops_.above(b);
      if (above != none && plan_of_[above] != none) {
        plan_of_[b] = plan_of_[above];
      } else if (loops_.is_header(b) && depth_of(b) < deepest) {
        RELOCO_RETURN_IF_ERROR(try_plan_loop(b, own));
      }
    }
    return {};
  }
  [[nodiscard]] std::uint32_t depth_of(std::uint32_t b) const noexcept {
    std::uint32_t depth = 0;
    for (b = loops_.above(b); b != none && depth < deepest; b = loops_.above(b)) {
      ++depth;
    }
    return depth;
  }

  [[nodiscard]] reloco::result<void> try_plan_loop(std::uint32_t h, std::uint64_t own) noexcept {
    candidates_.clear();
    std::uint64_t usable = own;
    std::size_t copied = 0;
    const std::size_t size = loops_.body(h).size();
    for (std::size_t n = 0; n < size; ++n) {
      const std::uint32_t b = loops_.body(h)[n];
      if (f_.blocks_[b].shape.parameter_count > most_parameters) {
        return {};
      }
      for (std::uint32_t i = f_.blocks_[b].first; i != none; i = f_.instructions_[i].next) {
        const instruction in = f_.instructions_[i];
        if (in.op == opcode::call) {
          const effects touched = m_.symbols_[word(in, 0)].touches;
          usable &= ~(touched.reads | touched.writes);
        }
        const bool access = in.op == opcode::load || in.op == opcode::store;
        // What is moved out of this loop reads the memory before it.
        const bool stays = moved_to_[i] == none || (moved_to_[i] != h && loops_.contains(h, moved_to_[i]));
        if (access && stays && ((own >> word(in, 0)) & 1U) != 0U) {
          usable = RELOCO_TRY(try_add_candidate(in, usable));
        }
        if (stays && !is_terminator(in.op) && has_targets(in)) {
          const std::uint32_t to = word(in, first_target(in));
          usable &= ~(f_.blocks_[to].kind == block_kind::slow ? slow_writes_[to] : 0U);
          if (costed_[to] != h) {
            costed_[to] = h;
            copied += most_cells + size_of(to);
          }
        }
      }
      if (usable == 0U) {
        return {};
      }
    }
    return try_choose(h, usable, copied);
  }

  [[nodiscard]] std::size_t size_of(std::uint32_t b) const noexcept {
    std::size_t size = 0;
    for (std::uint32_t i = f_.blocks_[b].first; i != none && size <= to_copy_; i = f_.instructions_[i].next) {
      ++size;
    }
    return size + (f_.blocks_[b].shape.parameter_count > most_parameters ? to_copy_ : 0U);
  }

  [[nodiscard]] bool is_argument(std::uint32_t v) const noexcept {
    return f_.values_[v].kind == value_kind::parameter && f_.values_[v].definition == 0U;
  }

  /** @brief Adds the access @p in to a private region. Gives those of the regions @p usable that still are. */
  [[nodiscard]] reloco::result<std::uint64_t> try_add_candidate(const instruction &in, std::uint64_t usable) noexcept {
    const cell at = cell_of(f_, in);
    const std::uint64_t without = usable & ~(std::uint64_t{1} << at.where);
    if (in.flags.contains(attribute::has_slow) || !is_argument(at.base)) {
      return without;
    }
    bool conflicts = in.flags.contains(attribute::volatile_);
    for (std::size_t k = 0; k < candidates_.size(); ++k) {
      kept_cell each = candidates_[k];
      if (same_cell(each.at, at)) {
        each.is_stored = each.is_stored || in.op == opcode::store;
        each.conflicts = each.conflicts || conflicts;
        each.flags = each.flags & in.flags;
        candidates_[k] = each;
        return usable;
      }
    }
    if (candidates_.size() >= most_cells) {
      return without;
    }
    for (std::size_t k = 0; k < candidates_.size(); ++k) {
      if (may_touch(candidates_[k].at, at)) {
        candidates_[k].conflicts = true;
        conflicts = true;
      }
    }
    RELOCO_RETURN_IF_ERROR(candidates_.try_push_back(kept_cell{at, in.flags, in.op == opcode::store, conflicts, none}));
    return usable;
  }

  [[nodiscard]] reloco::result<void> try_choose(std::uint32_t h, std::uint64_t usable, std::size_t copied) noexcept {
    plan made{h, static_cast<std::uint32_t>(cells_.size()), 0, 0};
    for (const bool stored : {true, false}) {
      for (std::size_t k = 0; k < candidates_.size(); ++k) {
        const kept_cell each = candidates_[k];
        if (each.is_stored == stored && !each.conflicts && ((usable >> each.at.where) & 1U) != 0U) {
          RELOCO_RETURN_IF_ERROR(cells_.try_push_back(each));
          ++made.count;
          made.stored += stored ? 1U : 0U;
        }
      }
    }
    if (made.count == 0U) {
      return {};
    }
    if (made.stored > 0U) {
      if (copied > to_copy_) {
        cells_.truncate(made.first);
        return {};
      }
      to_copy_ -= copied;
    }
    plan_of_[h] = static_cast<std::uint32_t>(plans_.size());
    useful_ = true;
    return plans_.try_push_back(made);
  }

  // Writing the new function. `new_values_` has the new number of each value that has been written.

  [[nodiscard]] plan plan_at(std::uint32_t p) const noexcept { return p == none ? plan{} : plans_[p]; }
  [[nodiscard]] bool starts_plan(std::uint32_t h) const noexcept {
    return plan_of_[h] != none && plans_[plan_of_[h]].header == h;
  }
  [[nodiscard]] bool has_preheader(std::uint32_t b) const noexcept { return before_[b] != none; }
  /** @brief The plan for the blocks around the loop @p h. */
  [[nodiscard]] std::uint32_t plan_around(std::uint32_t h) const noexcept {
    return starts_plan(h) ? none : plan_of_[h];
  }

  [[nodiscard]] reloco::result<void> try_write() noexcept {
    const std::size_t count = f_.blocks_.size();
    RELOCO_RETURN_IF_ERROR(at_.try_resize(count, none));
    RELOCO_RETURN_IF_ERROR(before_.try_resize(count, none));
    RELOCO_RETURN_IF_ERROR(last_copy_.try_resize(count, none));
    RELOCO_RETURN_IF_ERROR(new_values_.try_resize(f_.values_.size(), none));
    for (std::uint32_t v = 0; v < f_.values_.size(); ++v) {
      const value_info info = f_.values_[v];
      if (info.kind == value_kind::constant) {
        const auto definition = static_cast<std::uint32_t>(made_.constants_.size());
        const std::uint64_t bits = f_.constants_[info.definition];
        RELOCO_RETURN_IF_ERROR(made_.constants_.try_push_back(bits));
        new_values_[v] = static_cast<std::uint32_t>(made_.values_.size());
        RELOCO_RETURN_IF_ERROR(made_.try_add_value(value_kind::constant, info.of, definition));
      }
    }
    for (std::size_t n = 0; n < layout_.size(); ++n) {
      const std::uint32_t b = layout_[n];
      if (first_moved_[b] != none || starts_plan(b)) {
        const std::uint32_t before = RELOCO_TRY(try_add_block(b, plan_around(b)));
        before_[b] = before;
      }
      const std::uint32_t at = RELOCO_TRY(try_add_block(b, plan_of_[b]));
      at_[b] = at;
    }
    for (std::uint32_t b = 0; b < count; ++b) {
      if (!is_normal(b)) {
        const std::uint32_t at = RELOCO_TRY(try_add_block(b, none));
        at_[b] = at;
      }
    }
    for (std::size_t n = 0; n < layout_.size(); ++n) {
      if (has_preheader(layout_[n])) {
        RELOCO_RETURN_IF_ERROR(try_write_preheader(layout_[n]));
      }
      RELOCO_RETURN_IF_ERROR(try_write_block(layout_[n]));
    }
    for (std::uint32_t b = 0; b < count; ++b) {
      if (!is_normal(b)) {
        RELOCO_RETURN_IF_ERROR(try_write_rare(b, at_[b], none));
      }
    }
    for (std::size_t n = 0; n < copies_.size(); ++n) {
      const copy each = copies_[n];
      RELOCO_RETURN_IF_ERROR(try_write_rare(each.of, each.at, each.plan));
    }
    return {};
  }

  /** @brief A new block like @p b, with the cells that @p p stores as additional parameters. */
  [[nodiscard]] reloco::result<std::uint32_t> try_add_block(std::uint32_t b, std::uint32_t p) noexcept {
    block_info info = f_.blocks_[b];
    const auto index = static_cast<std::uint32_t>(made_.blocks_.size());
    const std::uint32_t first = info.first_parameter;
    info.first = none;
    info.last = none;
    info.first_parameter = static_cast<std::uint32_t>(made_.values_.size());
    types_.clear();
    for (std::uint32_t k = 0; k < info.shape.parameter_count; ++k) {
      RELOCO_RETURN_IF_ERROR(types_.try_push_back(f_.values_[std::size_t{first} + k].of));
    }
    const plan kept = plan_at(p);
    for (std::uint32_t k = 0; k < kept.stored; ++k) {
      RELOCO_RETURN_IF_ERROR(types_.try_push_back(cells_[std::size_t{kept.first} + k].at.of));
    }
    for (std::size_t k = 0; k < types_.size(); ++k) {
      RELOCO_RETURN_IF_ERROR(made_.try_add_value(value_kind::parameter, types_[k], index));
    }
    if (kept.stored > 0U) {
      const std::size_t given = std::size_t{info.shape.first} + info.shape.parameter_count;
      const reloco::array<type, 1> results{{info.shape.result_count > 0U ? m_.types_[given] : type::i32}};
      info.shape = RELOCO_TRY(
          m_.try_add_signature(types_, reloco::span<const type>(results).subspan(0, info.shape.result_count)));
    }
    RELOCO_RETURN_IF_ERROR(made_.blocks_.try_push_back(info));
    return index;
  }

  /** @brief The parameters of @p b now mean those of the new block @p at, and the cells of @p p those after them. */
  [[nodiscard]] reloco::result<void> try_enter(std::uint32_t b, std::uint32_t at, std::uint32_t p) noexcept {
    const std::uint32_t first = made_.blocks_[at].first_parameter;
    const block_info info = f_.blocks_[b];
    for (std::uint32_t k = 0; k < info.shape.parameter_count; ++k) {
      new_values_[std::size_t{info.first_parameter} + k] = first + k;
    }
    const plan kept = plan_at(p);
    current_.clear();
    for (std::uint32_t k = 0; k < kept.count; ++k) {
      const std::uint32_t v =
          k < kept.stored ? first + info.shape.parameter_count + k : cells_[std::size_t{kept.first} + k].loaded;
      RELOCO_RETURN_IF_ERROR(current_.try_push_back(v));
    }
    return {};
  }

  /** @brief Appends @p in to the new block @p at, with `words_` for operands and new results. */
  [[nodiscard]] reloco::result<void> try_append(instruction in, std::uint32_t at) noexcept {
    const std::uint32_t old = in.first_result;
    const auto index = static_cast<std::uint32_t>(made_.instructions_.size());
    in.first_operand = static_cast<std::uint32_t>(made_.operands_.size());
    in.operand_count = static_cast<std::uint16_t>(words_.size());
    in.first_result = static_cast<std::uint32_t>(made_.values_.size());
    in.parent = at;
    in.next = none;
    RELOCO_RETURN_IF_ERROR(made_.operands_.try_append(reloco::span<const std::uint32_t>(words_)));
    for (std::uint32_t k = 0; k < in.result_count; ++k) {
      const std::uint32_t v = in.first_result + k;
      const type t = old == none ? in.of : f_.values_[std::size_t{old} + k].of;
      RELOCO_RETURN_IF_ERROR(made_.try_add_value(value_kind::result, t, index));
      if (old != none) {
        new_values_[std::size_t{old} + k] = v;
      }
    }
    return made_.try_append(in);
  }

  [[nodiscard]] reloco::result<void> try_add_word(std::uint32_t w) noexcept { return words_.try_push_back(w); }

  /** @brief Appends the store of the cell @p c to the new block @p at. */
  [[nodiscard]] reloco::result<void> try_store(const kept_cell &c, std::uint32_t v, std::uint32_t at) noexcept {
    instruction in;
    in.op = opcode::store;
    in.of = c.at.of;
    in.flags = c.flags;
    in.first_result = none;
    words_.clear();
    for (const std::uint32_t w : {c.at.where, static_cast<std::uint32_t>(c.at.offset), v, new_values_[c.at.base]}) {
      RELOCO_RETURN_IF_ERROR(words_.try_push_back(w));
    }
    return try_append(in, at);
  }
  [[nodiscard]] reloco::result<std::uint32_t> try_load(const kept_cell &c, std::uint32_t at) noexcept {
    instruction in;
    in.op = opcode::load;
    in.of = c.at.of;
    in.flags = c.flags;
    in.first_result = none;
    in.result_count = 1;
    const auto v = static_cast<std::uint32_t>(made_.values_.size());
    words_.clear();
    for (const std::uint32_t w : {c.at.where, static_cast<std::uint32_t>(c.at.offset), new_values_[c.at.base]}) {
      RELOCO_RETURN_IF_ERROR(words_.try_push_back(w));
    }
    RELOCO_RETURN_IF_ERROR(try_append(in, at));
    return v;
  }

  /** @brief What is moved out of the loop @p h, then loads of its cells. */
  [[nodiscard]] reloco::result<void> try_write_preheader(std::uint32_t h) noexcept {
    const std::uint32_t at = before_[h];
    const std::uint32_t around = plan_around(h);
    RELOCO_RETURN_IF_ERROR(try_enter(h, at, around));
    for (std::uint32_t i = first_moved_[h]; i != none; i = next_moved_[i]) {
      RELOCO_RETURN_IF_ERROR(try_write_instruction(i, at, around));
    }
    const plan kept = starts_plan(h) ? plan_at(plan_of_[h]) : plan{};
    for (std::uint32_t k = 0; k < kept.count; ++k) {
      const std::size_t c = std::size_t{kept.first} + k;
      const kept_cell each = cells_[c];
      const std::uint32_t v = RELOCO_TRY(try_load(each, at));
      cells_[c].loaded = v;
    }
    words_.clear();
    const std::uint32_t stored = starts_plan(h) ? kept.stored : plan_at(around).stored;
    const std::uint32_t own = f_.blocks_[h].shape.parameter_count;
    RELOCO_RETURN_IF_ERROR(try_add_word(at_[h]));
    RELOCO_RETURN_IF_ERROR(try_add_word(own + stored));
    for (std::uint32_t k = 0; k < own; ++k) {
      RELOCO_RETURN_IF_ERROR(try_add_word(new_values_[std::size_t{f_.blocks_[h].first_parameter} + k]));
    }
    for (std::uint32_t k = 0; k < stored; ++k) {
      const std::uint32_t v = starts_plan(h) ? cells_[std::size_t{kept.first} + k].loaded : current_[k];
      RELOCO_RETURN_IF_ERROR(try_add_word(v));
    }
    return try_append(branch(), at);
  }
  [[nodiscard]] static instruction branch() noexcept {
    instruction in;
    in.op = opcode::br;
    in.first_result = none;
    return in;
  }

  [[nodiscard]] reloco::result<void> try_write_block(std::uint32_t b) noexcept {
    RELOCO_RETURN_IF_ERROR(try_enter(b, at_[b], plan_of_[b]));
    from_ = b;
    for (std::uint32_t i = f_.blocks_[b].first; i != none; i = f_.instructions_[i].next) {
      if (moved_to_[i] == none) {
        RELOCO_RETURN_IF_ERROR(try_write_instruction(i, at_[b], plan_of_[b]));
      }
    }
    return {};
  }

  /** @brief The exit or slow block @p b, which starts by storing the cells of @p p. */
  [[nodiscard]] reloco::result<void> try_write_rare(std::uint32_t b, std::uint32_t at, std::uint32_t p) noexcept {
    RELOCO_RETURN_IF_ERROR(try_enter(b, at, p));
    const plan kept = plan_at(p);
    for (std::uint32_t k = 0; k < kept.stored; ++k) {
      const kept_cell each = cells_[std::size_t{kept.first} + k];
      RELOCO_RETURN_IF_ERROR(try_store(each, current_[k], at));
    }
    for (std::uint32_t i = f_.blocks_[b].first; i != none; i = f_.instructions_[i].next) {
      RELOCO_RETURN_IF_ERROR(try_write_instruction(i, at, none));
    }
    return {};
  }

  /** @brief Which cell of @p p, whose values are in `current_`, the instruction @p in loads or stores, or `none`. */
  [[nodiscard]] std::uint32_t cell_in(const plan &p, const instruction &in) const noexcept {
    if (in.op != opcode::load && in.op != opcode::store) {
      return none;
    }
    const cell at = cell_of(f_, in);
    for (std::uint32_t k = 0; k < p.count; ++k) {
      if (same_cell(cells_[std::size_t{p.first} + k].at, at)) {
        return k;
      }
    }
    return none;
  }

  /** @brief Writes @p i to the new block @p at, where the cells of @p p are in values. */
  [[nodiscard]] reloco::result<void> try_write_instruction(std::uint32_t i, std::uint32_t at,
                                                           std::uint32_t p) noexcept {
    const instruction in = f_.instructions_[i];
    const std::uint32_t c = cell_in(plan_at(p), in);
    if (c != none) {
      if (in.op == opcode::load) {
        new_values_[in.first_result] = current_[c];
      } else {
        current_[c] = new_values_[word(in, 2)];
      }
      return {};
    }
    if (in.op == opcode::switch_) {
      return try_write_switch(in, at, p);
    }
    const std::size_t targets = has_targets(in) ? first_target(in) : in.operand_count;
    // Blocks on the way out are written first, since they use `words_`, too.
    const std::uint32_t first = targets < in.operand_count ? RELOCO_TRY(try_find_target(in, targets, p)) : none;
    const std::size_t other = in.op == opcode::br_if ? targets + 2U + word(in, targets + 1U) : in.operand_count;
    const std::uint32_t second = other < in.operand_count ? RELOCO_TRY(try_find_target(in, other, p)) : none;
    words_.clear();
    const bool access = in.op == opcode::load || in.op == opcode::store;
    const std::size_t raw = access                                                                           ? 2U
                            : in.op == opcode::call || in.op == opcode::tail_call || in.op == opcode::source ? 1U
                                                                                                             : 0U;
    for (std::size_t k = 0; k < targets; ++k) {
      const std::uint32_t w = k < raw ? word(in, k) : new_values_[word(in, k)];
      RELOCO_RETURN_IF_ERROR(words_.try_push_back(w));
    }
    if (first != none) {
      RELOCO_RETURN_IF_ERROR(try_add_target(in, targets, first, p));
    }
    if (second != none) {
      RELOCO_RETURN_IF_ERROR(try_add_target(in, other, second, p));
    }
    return try_append(in, at);
  }

  [[nodiscard]] reloco::result<void> try_write_switch(const instruction &in, std::uint32_t at,
                                                      std::uint32_t p) noexcept {
    // As above, blocks on the way out are written first.
    ways_.clear();
    for (std::size_t k = 1; k < in.operand_count; k = next_case(f_.operands(in), k)) {
      const std::uint32_t to = RELOCO_TRY(try_find_target(in, k, p));
      RELOCO_RETURN_IF_ERROR(ways_.try_push_back(to));
    }
    words_.clear();
    RELOCO_RETURN_IF_ERROR(try_add_word(new_values_[word(in, 0)]));
    std::size_t way = 0;
    for (std::size_t k = 1; k < in.operand_count; k = next_case(f_.operands(in), k)) {
      if (k > 1U) {
        RELOCO_RETURN_IF_ERROR(try_add_word(word(in, k - 2U)));
        RELOCO_RETURN_IF_ERROR(try_add_word(word(in, k - 1U)));
      }
      RELOCO_RETURN_IF_ERROR(try_add_target(in, k, ways_[way++], p));
    }
    return try_append(in, at);
  }

  /** @brief Where the target at the operand @p k of @p in is now, for a block with the plan @p p. */
  [[nodiscard]] reloco::result<std::uint32_t> try_find_target(const instruction &in, std::size_t k,
                                                              std::uint32_t p) noexcept {
    const std::uint32_t to = word(in, k);
    const plan kept = plan_at(p);
    if (!is_terminator(in.op)) {
      return kept.stored == 0U ? reloco::result<std::uint32_t>(at_[to]) : try_find_copy(to, p);
    }
    const bool enters = has_preheader(to) && !loops_.contains(to, from_);
    const std::uint32_t at = enters ? before_[to] : at_[to];
    const std::uint32_t there = enters ? plan_around(to) : is_normal(to) ? plan_of_[to] : none;
    if (there == p || kept.stored == 0U) {
      return at;
    }
    // A block on the way out of the loop.
    const auto out = static_cast<std::uint32_t>(made_.blocks_.size());
    block_info info;
    info.first_parameter = static_cast<std::uint32_t>(made_.values_.size());
    RELOCO_RETURN_IF_ERROR(made_.blocks_.try_push_back(info));
    for (std::uint32_t c = 0; c < kept.stored; ++c) {
      const kept_cell each = cells_[std::size_t{kept.first} + c];
      RELOCO_RETURN_IF_ERROR(try_store(each, current_[c], out));
    }
    words_.clear();
    RELOCO_RETURN_IF_ERROR(try_add_target(in, k, at, none));
    RELOCO_RETURN_IF_ERROR(try_append(branch(), out));
    return out;
  }

  /** @brief Appends the target at the operand @p k of @p in, which is now @p at, to `words_`. */
  [[nodiscard]] reloco::result<void> try_add_target(const instruction &in, std::size_t k, std::uint32_t at,
                                                    std::uint32_t p) noexcept {
    const std::uint32_t passed = word(in, k + 1U);
    const std::uint32_t taken = made_.blocks_[at].shape.parameter_count;
    RELOCO_RETURN_IF_ERROR(try_add_word(at));
    RELOCO_RETURN_IF_ERROR(try_add_word(taken));
    if (taken == 0U) {
      return {}; // also a block on the way out, which passes the arguments on
    }
    for (std::uint32_t a = 0; a < passed; ++a) {
      RELOCO_RETURN_IF_ERROR(try_add_word(new_values_[word(in, k + 2U + a)]));
    }
    for (std::uint32_t c = 0; p != none && passed + c < taken; ++c) {
      RELOCO_RETURN_IF_ERROR(try_add_word(current_[c]));
    }
    return {};
  }

  /** @brief The copy of the exit or slow block @p b that stores the cells of @p p. */
  [[nodiscard]] reloco::result<std::uint32_t> try_find_copy(std::uint32_t b, std::uint32_t p) noexcept {
    for (std::uint32_t c = last_copy_[b]; c != none; c = copies_[c].next) {
      if (copies_[c].plan == p) {
        return copies_[c].at;
      }
    }
    const std::uint32_t at = RELOCO_TRY(try_add_block(b, p));
    RELOCO_RETURN_IF_ERROR(copies_.try_push_back(copy{b, p, at, last_copy_[b]}));
    last_copy_[b] = static_cast<std::uint32_t>(copies_.size() - 1U);
    return at;
  }

  module &m_;
  const function &f_;
  function made_;
  reloco::allocator_ref alloc_;
  loop_tree loops_;
  bool useful_ = false;
  std::uint32_t from_ = none; ///< The block that is written.
  std::size_t to_copy_ = 0;   ///< So many more instructions may be copied.
  reloco::vector<std::uint32_t> layout_;
  reloco::vector<std::uint64_t> slow_writes_; ///< The regions that a block may write itself.
  reloco::vector<std::uint32_t> moved_to_;    ///< By instruction: out of which loop.
  reloco::vector<std::uint32_t> next_moved_;  ///< The next that is moved out of the same loop.
  reloco::vector<std::uint32_t> first_moved_; ///< By loop.
  reloco::vector<std::uint32_t> last_moved_;
  reloco::vector<std::uint32_t> moved_count_;
  reloco::vector<std::uint32_t> plan_of_; ///< By block.
  reloco::vector<plan> plans_;
  reloco::vector<kept_cell> cells_;
  reloco::vector<kept_cell> candidates_;
  reloco::vector<std::uint32_t> costed_; ///< By block: the last loop that a copy was counted for.
  reloco::vector<std::uint32_t> at_;     ///< By block: the new one.
  reloco::vector<std::uint32_t> before_; ///< By block: the new preheader, or `none`.
  reloco::vector<std::uint32_t> new_values_;
  reloco::vector<std::uint32_t> current_;   ///< The new values that the cells of the plan have now.
  reloco::vector<std::uint32_t> last_copy_; ///< By block, of the list of copies.
  reloco::vector<copy> copies_;
  reloco::vector<std::uint32_t> words_;
  reloco::vector<std::uint32_t> ways_; ///< The new targets of a `switch_`.
  reloco::vector<type> types_;
};

} // namespace detail
