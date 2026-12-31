// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file optimizer.ipp
 * @brief Out-of-line bodies for `optimizer.hpp`, which includes this inside `namespace microjit::ir`.
 */

namespace detail {

/** @brief The condition that holds when @p c does not. */
[[nodiscard]] constexpr int_cond inverse(int_cond c) noexcept {
  switch (c) {
  case int_cond::eq:
    return int_cond::ne;
  case int_cond::ne:
    return int_cond::eq;
  case int_cond::ult:
    return int_cond::uge;
  case int_cond::ule:
    return int_cond::ugt;
  case int_cond::ugt:
    return int_cond::ule;
  case int_cond::uge:
    return int_cond::ult;
  case int_cond::slt:
    return int_cond::sge;
  case int_cond::sle:
    return int_cond::sgt;
  case int_cond::sgt:
    return int_cond::sle;
  default:
    return int_cond::slt;
  }
}

/** @brief The condition for b and a that is the same as @p c for a and b. */
[[nodiscard]] constexpr int_cond mirrored(int_cond c) noexcept {
  switch (c) {
  case int_cond::ult:
    return int_cond::ugt;
  case int_cond::ule:
    return int_cond::uge;
  case int_cond::ugt:
    return int_cond::ult;
  case int_cond::uge:
    return int_cond::ule;
  case int_cond::slt:
    return int_cond::sgt;
  case int_cond::sle:
    return int_cond::sge;
  case int_cond::sgt:
    return int_cond::slt;
  case int_cond::sge:
    return int_cond::sle;
  default:
    return c;
  }
}

[[nodiscard]] constexpr bool is_commutative(int_op op) noexcept {
  switch (op) {
  case int_op::add:
  case int_op::mul:
  case int_op::umulh:
  case int_op::smulh:
  case int_op::and_:
  case int_op::or_:
  case int_op::xor_:
  case int_op::umin:
  case int_op::umax:
  case int_op::smin:
  case int_op::smax:
    return true;
  default:
    return false;
  }
}

/** @brief Optimizes a copy of one verified function. Its steps are in the order of the members below. */
class RELOCO_OWNER function_optimizer {
public:
  static constexpr std::uint32_t none = handle<void>::none;

  function_optimizer(module &m RELOCO_LIFETIMEBOUND, symbol self,
                     reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : m_(m), alloc_(alloc), f_(alloc, self), last_edge_(alloc), edges_(alloc), order_(alloc), reached_(alloc),
        left_(alloc), effects_(alloc), stack_(alloc), replaced_(alloc), known_(alloc), table_(alloc), facts_(alloc),
        saved_(alloc), saved_at_(alloc), loops_(alloc), words_(alloc), dropped_(alloc), pending_(alloc),
        live_values_(alloc), live_instructions_(alloc) {}

  [[nodiscard]] reloco::result<void> try_run(const optimizer_options &options) noexcept {
    const std::uint32_t body = m_.symbols_[f_.self().index].body;
    RELOCO_RETURN_IF_ERROR(try_copy(f_, m_.functions_[body]));
    read_only_ = regions_of(m_, region_kind::read_only);
    bool improved = false;
    for (std::uint32_t pass = 0;; ++pass) {
      bool done = false;
      for (std::uint32_t round = 0; !done && round < options.rounds; ++round) {
        changed_ = false;
        RELOCO_RETURN_IF_ERROR(try_round());
        done = !changed_;
        improved = improved || changed_;
      }
      // The rounds have left only blocks that can be reached.
      if (pass >= options.loop_passes || options.rounds == 0U) {
        break;
      }
      const bool better = RELOCO_TRY(try_improve_loops());
      if (!better) {
        break;
      }
      improved = true;
    }
    if (!improved) {
      return {};
    }
    function made(m_.alloc_, f_.self());
    RELOCO_RETURN_IF_ERROR(try_copy(made, f_));
    m_.functions_[body] = std::move(made);
    return {};
  }

private:
  /** @brief A way from an instruction to a block. */
  struct edge {
    std::uint32_t from = none; ///< The instruction.
    std::uint32_t at = 0;      ///< Where in all operands the target is.
    std::uint32_t next = none; ///< Another edge to the same block.
  };
  /** @brief The truth value is known in a block and in those it dominates. */
  struct knowledge {
    std::uint32_t since = none;
    bool holds = false;
  };
  struct table_entry {
    std::uint32_t hash = 0;
    std::uint32_t value = none;
  };
  /** @brief What is in memory. */
  struct fact {
    cell at{};
    std::uint32_t value = none;
  };
  struct range {
    std::uint32_t first = 0;
    std::uint32_t count = 0;
  };

  // Bounds that keep the time linear.
  static constexpr std::size_t most_facts = 32;
  static constexpr std::uint32_t most_probes = 32;

  [[nodiscard]] static reloco::result<void> try_copy(function &to, const function &from) noexcept {
    RELOCO_RETURN_IF_ERROR(to.blocks_.try_append(from.blocks()));
    RELOCO_RETURN_IF_ERROR(to.instructions_.try_append(from.instructions()));
    RELOCO_RETURN_IF_ERROR(to.values_.try_append(from.values()));
    RELOCO_RETURN_IF_ERROR(to.constants_.try_append(from.constants()));
    return to.operands_.try_append(reloco::span<const std::uint32_t>(from.operands_));
  }

  [[nodiscard]] reloco::result<bool> try_improve_loops() noexcept {
    function made(alloc_, f_.self());
    {
      loop_optimizer work(m_, f_, alloc_);
      const bool better = RELOCO_TRY(work.try_run());
      if (!better) {
        return false;
      }
      made = work.take();
    }
    f_ = std::move(made);
    return true;
  }

  [[nodiscard]] reloco::result<void> try_round() noexcept {
    RELOCO_RETURN_IF_ERROR(try_index());
    absorb_exits();
    dominators tree(alloc_);
    RELOCO_RETURN_IF_ERROR(tree.try_compute(f_));
    RELOCO_RETURN_IF_ERROR(try_put_in_order(tree));
    RELOCO_RETURN_IF_ERROR(loops_.try_compute(f_, tree, reached_));
    if (loops_.regular()) {
      find_loop_writes();
    }
    RELOCO_RETURN_IF_ERROR(try_prepare());
    for (std::size_t i = 0; i < order_.size(); ++i) {
      RELOCO_RETURN_IF_ERROR(try_block(tree, order_[i]));
    }
    for (std::size_t i = 0; i < order_.size(); ++i) {
      if (!left_[order_[i]]) {
        RELOCO_RETURN_IF_ERROR(try_shorten(order_[i]));
      }
    }
    RELOCO_RETURN_IF_ERROR(try_index());
    for (std::size_t i = 0; i < order_.size(); ++i) {
      if (emitted(order_[i])) {
        merge(order_[i]);
        RELOCO_RETURN_IF_ERROR(try_drop_stores(order_[i]));
      }
    }
    RELOCO_RETURN_IF_ERROR(try_mark());
    simplify_unused_flags();
    return changed_ ? try_rebuild() : reloco::result<void>();
  }

  // Reading the function. An instruction that was removed has no parent, and stays in its list until the round ends.

  [[nodiscard]] bool gone(std::uint32_t i) const noexcept { return f_.instructions_[i].parent == none; }
  [[nodiscard]] std::uint32_t next(std::uint32_t i) const noexcept { return f_.instructions_[i].next; }
  [[nodiscard]] std::uint32_t word(const instruction &in, std::size_t k) const noexcept {
    return f_.operands_[std::size_t{in.first_operand} + k];
  }
  [[nodiscard]] bool is_constant(std::uint32_t v) const noexcept { return f_.values_[v].kind == value_kind::constant; }
  [[nodiscard]] reloco::optional<std::uint64_t> bits_of(std::uint32_t v) const noexcept {
    return is_constant(v) ? reloco::optional<std::uint64_t>(f_.constants_[f_.values_[v].definition])
                          : reloco::optional<std::uint64_t>();
  }
  [[nodiscard]] type type_of(std::uint32_t v) const noexcept { return f_.values_[v].of; }

  /** @brief The instruction that gives @p v, if it is a @p op with one result. */
  [[nodiscard]] reloco::optional<instruction> made_by(std::uint32_t v, opcode op) const noexcept {
    const value_info info = f_.values_[v];
    if (info.kind != value_kind::result || f_.instructions_[info.definition].op != op) {
      return reloco::nullopt;
    }
    return f_.instructions_[info.definition];
  }

  /** @brief The other operand and the constant, if @p v is made by @p op with a constant second operand. */
  struct with_constant {
    std::uint32_t value = none;
    std::uint64_t bits = 0;
  };
  [[nodiscard]] reloco::optional<with_constant> made_with_constant(std::uint32_t v, int_op op) const noexcept {
    const reloco::optional<instruction> in = made_by(v, opcode::integer);
    if (!in || in.value().sub != static_cast<std::uint8_t>(op)) {
      return reloco::nullopt;
    }
    const reloco::optional<std::uint64_t> bits = bits_of(word(in.value(), 1));
    return bits ? reloco::optional<with_constant>(with_constant{word(in.value(), 0), bits.value()})
                : reloco::optional<with_constant>();
  }

  /** @brief The value that is true when @p v is false, if there is one. */
  [[nodiscard]] std::uint32_t opposite(std::uint32_t v) const noexcept {
    if (type_of(v) != type::i1) {
      return none;
    }
    const reloco::optional<with_constant> flipped = made_with_constant(v, int_op::xor_);
    return flipped && flipped.value().bits == 1U ? flipped.value().value : none;
  }

  /** @brief The block that defines @p v, which is not a constant. */
  [[nodiscard]] std::uint32_t home(std::uint32_t v) const noexcept {
    const value_info info = f_.values_[v];
    return info.kind == value_kind::parameter ? info.definition : f_.instructions_[info.definition].parent;
  }
  [[nodiscard]] bool is_normal(std::uint32_t b) const noexcept { return f_.blocks_[b].kind == block_kind::normal; }

  /** @brief What happens in block @p a, before the place we are at in @p b, has happened on every way there. */
  [[nodiscard]] bool covers(const dominators &tree, std::uint32_t a, std::uint32_t b) const noexcept {
    return a == b || (a != none && is_normal(a) && is_normal(b) && tree.dominates(a, b));
  }
  [[nodiscard]] bool available(const dominators &tree, std::uint32_t v, std::uint32_t b) const noexcept {
    if (is_constant(v)) {
      return true;
    }
    const value_info info = f_.values_[v];
    return (info.kind == value_kind::parameter && info.definition == 0U) || covers(tree, home(v), b);
  }

  // Step 1: the edges of what can be reached, and what each block may write.

  [[nodiscard]] reloco::result<void> try_index() noexcept {
    const std::size_t count = f_.blocks_.size();
    edges_.clear();
    last_edge_.clear();
    reached_.clear();
    effects_.clear();
    RELOCO_RETURN_IF_ERROR(last_edge_.try_resize(count, none));
    RELOCO_RETURN_IF_ERROR(reached_.try_resize(count, false));
    RELOCO_RETURN_IF_ERROR(effects_.try_resize(count, std::uint64_t{0}));
    all_writes_ = 0;
    stack_.clear();
    reached_[0] = true;
    RELOCO_RETURN_IF_ERROR(stack_.try_push_back(0U));
    while (!stack_.empty()) {
      const std::uint32_t b = stack_[stack_.size() - 1U];
      RELOCO_RETURN_IF_ERROR(stack_.try_pop_back());
      std::uint64_t writes = 0;
      for (std::uint32_t i = f_.blocks_[b].first; i != none; i = next(i)) {
        if (!gone(i)) {
          writes |= writes_of(m_, f_, f_.instructions_[i], read_only_);
          RELOCO_RETURN_IF_ERROR(try_index_targets(i));
        }
      }
      effects_[b] = writes;
      all_writes_ |= writes;
    }
    return {};
  }

  [[nodiscard]] reloco::result<void> try_index_targets(std::uint32_t i) noexcept {
    const instruction in = f_.instructions_[i];
    reloco::result<void> done;
    visit_operand_places(
        f_.operands(in), in, [](std::size_t) {},
        [&](std::size_t at) {
          if (done) {
            done = try_add_edge(i, in.first_operand + static_cast<std::uint32_t>(at));
          }
        });
    return done;
  }

  [[nodiscard]] reloco::result<void> try_add_edge(std::uint32_t from, std::uint32_t at) noexcept {
    const std::uint32_t to = f_.operands_[at];
    RELOCO_RETURN_IF_ERROR(edges_.try_push_back(edge{from, at, last_edge_[to]}));
    last_edge_[to] = static_cast<std::uint32_t>(edges_.size() - 1U);
    if (!reached_[to]) {
      reached_[to] = true;
      return stack_.try_push_back(to);
    }
    return {};
  }

  /** @brief The edge still exists: the instruction may have been removed, or lead to fewer blocks now. */
  [[nodiscard]] bool exists(const edge &e) const noexcept {
    const instruction in = f_.instructions_[e.from];
    return in.parent != none && (left_.empty() || !left_[in.parent]) && e.at >= in.first_operand &&
           e.at - in.first_operand < in.operand_count;
  }

  /** @brief The only edge to @p b, or `none` if there are more or none. */
  [[nodiscard]] std::uint32_t only_edge(std::uint32_t b) const noexcept {
    std::uint32_t found = none;
    for (std::uint32_t e = last_edge_[b]; e != none; e = edges_[e].next) {
      if (exists(edges_[e])) {
        if (found != none) {
          return none;
        }
        found = e;
      }
    }
    return found;
  }

  /** @brief An exit block that only one `br` leads to is not a rare case: it continues that block. */
  void absorb_exits() noexcept {
    left_.clear();
    for (std::uint32_t b = 0; b < f_.blocks_.size(); ++b) {
      if (reached_[b] && f_.blocks_[b].kind == block_kind::exit) {
        const std::uint32_t e = only_edge(b);
        if (e != none && f_.instructions_[edges_[e].from].op == opcode::br) {
          f_.blocks_[b].kind = block_kind::normal;
        }
      }
    }
  }

  void find_loop_writes() noexcept {
    for (std::uint32_t b = 0; b < f_.blocks_.size(); ++b) {
      if (reached_[b] && is_normal(b)) {
        loops_.add_writes(b, effects_[b]);
      }
      for (std::uint32_t e = last_edge_[b]; f_.blocks_[b].kind == block_kind::slow && e != none; e = edges_[e].next) {
        loops_.add_writes(f_.instructions_[edges_[e].from].parent, effects_[b]);
      }
    }
    loops_.finish_writes();
  }

  /** @brief Blocks after what leads to them, except for loops. */
  [[nodiscard]] reloco::result<void> try_put_in_order(const dominators &tree) noexcept {
    order_.clear();
    for (const std::uint32_t b : tree.layout()) {
      if (reached_[b]) {
        RELOCO_RETURN_IF_ERROR(order_.try_push_back(b));
      }
    }
    for (const block_kind kind : {block_kind::slow, block_kind::exit}) {
      for (std::uint32_t b = 0; b < f_.blocks_.size(); ++b) {
        if (reached_[b] && f_.blocks_[b].kind == kind) {
          RELOCO_RETURN_IF_ERROR(order_.try_push_back(b));
        }
      }
    }
    changed_ = changed_ || order_.size() < f_.blocks_.size();
    return {};
  }

  // Step 2: replaces values and instructions, from definitions to uses.

  [[nodiscard]] reloco::result<void> try_prepare() noexcept {
    const std::size_t count = f_.values_.size();
    RELOCO_RETURN_IF_ERROR(left_.try_resize(f_.blocks_.size(), false));
    replaced_.clear();
    RELOCO_RETURN_IF_ERROR(replaced_.try_reserve(count + 2U));
    for (std::uint32_t v = 0; v < count; ++v) {
      RELOCO_RETURN_IF_ERROR(replaced_.try_push_back(v));
    }
    known_.clear();
    RELOCO_RETURN_IF_ERROR(known_.try_resize(count, knowledge{}));
    std::size_t size = 64;
    while (size / 2U < count) {
      size *= 2U;
    }
    table_.clear();
    RELOCO_RETURN_IF_ERROR(table_.try_resize(size, table_entry{}));
    saved_.clear();
    saved_at_.clear();
    RELOCO_RETURN_IF_ERROR(saved_at_.try_resize(f_.blocks_.size(), range{none, 0}));
    for (std::uint32_t v = 0; v < count; ++v) {
      if (is_constant(v)) {
        const std::uint32_t first = first_constant(v);
        replaced_[v] = first;
      }
    }
    false_ = RELOCO_TRY(try_constant(type::i1, 0));
    true_ = RELOCO_TRY(try_constant(type::i1, 1));
    return {};
  }

  [[nodiscard]] static constexpr std::uint32_t mix(std::uint32_t hash, std::uint32_t w) noexcept {
    const std::uint32_t h = (hash ^ w) * 0x9E3779B1U;
    return h ^ (h >> 15U);
  }
  [[nodiscard]] static constexpr std::uint32_t hash_of(type t, std::uint64_t bits) noexcept {
    return mix(mix(static_cast<std::uint32_t>(t), static_cast<std::uint32_t>(bits)),
               static_cast<std::uint32_t>(bits >> 32U));
  }
  /** @brief Of a constant or the first result of an instruction. */
  [[nodiscard]] std::uint32_t hash_of(std::uint32_t v) const noexcept {
    const value_info info = f_.values_[v];
    if (info.kind == value_kind::constant) {
      return hash_of(info.of, f_.constants_[info.definition]);
    }
    const instruction in = f_.instructions_[info.definition];
    std::uint32_t hash = 0x100U + static_cast<std::uint32_t>(in.op) + (static_cast<std::uint32_t>(in.of) << 12U) +
                         (static_cast<std::uint32_t>(in.sub) << 16U);
    for (std::size_t k = 0; k < in.operand_count; ++k) {
      hash = mix(hash, word(in, k));
    }
    return hash;
  }

  /** @brief Both are the same constant, or the first results of instructions that do the same. */
  [[nodiscard]] bool same(std::uint32_t v, std::uint32_t w) const noexcept {
    const value_info a = f_.values_[v];
    const value_info b = f_.values_[w];
    if (a.kind != b.kind || a.of != b.of) {
      return false;
    }
    if (a.kind == value_kind::constant) {
      return f_.constants_[a.definition] == f_.constants_[b.definition];
    }
    const instruction x = f_.instructions_[a.definition];
    const instruction y = f_.instructions_[b.definition];
    bool equal = x.op == y.op && x.of == y.of && x.sub == y.sub && x.operand_count == y.operand_count;
    for (std::size_t k = 0; equal && k < x.operand_count; ++k) {
      equal = word(x, k) == word(y, k);
    }
    return equal;
  }

  /** @brief Where in `table_` a value that is the same as @p v is or can be, or its size if it is too full there. */
  [[nodiscard]] std::size_t entry_for(std::uint32_t v, std::uint32_t hash) const noexcept {
    for (std::uint32_t n = 0; n < most_probes; ++n) {
      const std::size_t at = (std::size_t{hash} + n) & (table_.size() - 1U);
      const table_entry found = table_[at];
      if (found.value == none || (found.hash == hash && same(found.value, v))) {
        return at;
      }
    }
    return table_.size();
  }
  void set_entry(std::size_t at, std::uint32_t hash, std::uint32_t v) noexcept {
    if (at < table_.size()) { // else it is not found later, and only not shared
      table_[at] = table_entry{hash, v};
    }
  }
  /** @brief The first constant that is the same as @p v. */
  [[nodiscard]] std::uint32_t first_constant(std::uint32_t v) noexcept {
    const std::uint32_t hash = hash_of(v);
    const std::size_t at = entry_for(v, hash);
    if (at < table_.size() && table_[at].value != none) {
      return table_[at].value;
    }
    set_entry(at, hash, v);
    return v;
  }

  [[nodiscard]] reloco::result<std::uint32_t> try_constant(type t, std::uint64_t bits) noexcept {
    const std::uint32_t hash = hash_of(t, bits);
    for (std::uint32_t n = 0; n < most_probes; ++n) {
      const table_entry found = table_[(std::size_t{hash} + n) & (table_.size() - 1U)];
      if (found.value == none) {
        break;
      }
      if (found.hash == hash && is_constant(found.value) && type_of(found.value) == t && bits_of(found.value) == bits) {
        return found.value;
      }
    }
    const auto v = static_cast<std::uint32_t>(f_.values_.size());
    const auto definition = static_cast<std::uint32_t>(f_.constants_.size());
    RELOCO_RETURN_IF_ERROR(f_.constants_.try_push_back(bits));
    RELOCO_RETURN_IF_ERROR(f_.try_add_value(value_kind::constant, t, definition));
    RELOCO_RETURN_IF_ERROR(replaced_.try_push_back(v));
    RELOCO_RETURN_IF_ERROR(known_.try_push_back(knowledge{}));
    static_cast<void>(first_constant(v));
    return v;
  }

  [[nodiscard]] reloco::result<void> try_block(const dominators &tree, std::uint32_t b) noexcept {
    if (b != 0U && !enter(b)) {
      left_[b] = true; // every way here was decided against
      changed_ = true;
      return {};
    }
    RELOCO_RETURN_IF_ERROR(try_enter_memory(tree, b));
    for (std::uint32_t i = f_.blocks_[b].first; i != none; i = next(i)) {
      if (gone(i)) {
        continue;
      }
      replace_operands(tree, i, b);
      bool again = true;
      for (unsigned n = 0; again && n < 8U; ++n) {
        again = RELOCO_TRY(try_simplify(i));
      }
      if (!gone(i)) {
        RELOCO_RETURN_IF_ERROR(try_reuse(tree, i, b));
      }
    }
    const auto first = static_cast<std::uint32_t>(saved_.size());
    if (is_normal(b)) {
      RELOCO_RETURN_IF_ERROR(saved_.try_append(reloco::span<const fact>(facts_)));
    }
    saved_at_[b] = range{first, static_cast<std::uint32_t>(facts_.size())};
    return {};
  }

  [[nodiscard]] bool visited(std::uint32_t b) const noexcept { return saved_at_[b].first != none; }

  /** @brief Replaces the parameters of @p b that are always the same. False if nothing leads there any more. */
  [[nodiscard]] bool enter(std::uint32_t b) noexcept {
    bool entered = false;
    bool later = false;
    for (std::uint32_t e = last_edge_[b]; e != none; e = edges_[e].next) {
      const std::uint32_t from = exists(edges_[e]) ? f_.instructions_[edges_[e].from].parent : b;
      entered = entered || visited(from);
      later = later || from != b;
    }
    if (!entered) {
      // The way from above is gone, but a loop with more than one entry may still come here from below. Nothing is
      // known then about what it passes.
      return later && !loops_.regular();
    }
    const block_info info = f_.blocks_[b];
    for (std::uint32_t k = 0; k < info.shape.parameter_count; ++k) {
      const std::uint32_t p = info.first_parameter + k;
      const std::uint32_t v = always(b, k, p);
      if (v != none && (is_normal(b) || is_constant(v) || is_argument(v))) {
        replaced_[p] = v;
        changed_ = true;
      }
    }
    learn_from_branch(b);
    return true;
  }

  [[nodiscard]] bool is_argument(std::uint32_t v) const noexcept {
    return f_.values_[v].kind == value_kind::parameter && f_.values_[v].definition == 0U;
  }

  /**
   * @brief What parameter @p k of @p b, which is @p p, always is, or `none`.
   *
   * It may be passed on by a loop. Any other value that all edges agree on is defined on every way here.
   */
  [[nodiscard]] std::uint32_t always(std::uint32_t b, std::uint32_t k, std::uint32_t p) const noexcept {
    std::uint32_t v = none;
    for (std::uint32_t e = last_edge_[b]; e != none; e = edges_[e].next) {
      if (!exists(edges_[e])) {
        continue;
      }
      const std::uint32_t passed = replaced_[f_.operands_[std::size_t{edges_[e].at} + 2U + k]];
      if (passed != p && v != none && passed != v) {
        return none;
      }
      v = passed != p ? passed : v;
    }
    return v;
  }

  void learn(std::uint32_t v, std::uint32_t b, bool holds) noexcept {
    if (!is_constant(v)) {
      known_[v] = knowledge{b, holds};
      const std::uint32_t other = opposite(v);
      if (other != none) {
        known_[other] = knowledge{b, !holds};
      }
    }
  }

  void learn_from_branch(std::uint32_t b) noexcept {
    const std::uint32_t e = only_edge(b);
    if (e == none || !is_normal(b)) {
      return;
    }
    const instruction in = f_.instructions_[edges_[e].from];
    if (in.op == opcode::br_if) {
      learn(word(in, 0), b, edges_[e].at == in.first_operand + 1U);
    }
  }

  void replace_operands(const dominators &tree, std::uint32_t i, std::uint32_t b) noexcept {
    const instruction in = f_.instructions_[i];
    visit_operand_places(
        f_.operands(in), in,
        [&](std::size_t at) {
          const std::size_t place = in.first_operand + at;
          const std::uint32_t before = f_.operands_[place];
          std::uint32_t v = replaced_[before];
          if (type_of(v) == type::i1 && covers(tree, known_[v].since, b)) {
            v = known_[v].holds ? true_ : false_;
          }
          f_.operands_[place] = v;
          changed_ = changed_ || (v != before && !(is_constant(v) && is_constant(before)));
        },
        [](std::size_t) {});
  }

  // Changing an instruction. These give what `try_simplify` returns: whether to look at it again.

  void remove(std::uint32_t i) noexcept {
    f_.instructions_[i].parent = none;
    changed_ = true;
  }
  /** @brief The only result of @p i is @p v, which was known before. */
  [[nodiscard]] bool becomes(std::uint32_t i, std::uint32_t v) noexcept {
    replaced_[f_.instructions_[i].first_result] = v;
    remove(i);
    return false;
  }
  [[nodiscard]] reloco::result<bool> try_become(std::uint32_t i, std::uint64_t bits) noexcept {
    const std::uint32_t c = RELOCO_TRY(try_constant(type_of(f_.instructions_[i].first_result), bits));
    return becomes(i, c);
  }
  [[nodiscard]] reloco::result<bool> try_become(std::uint32_t i, int_with_flag both) noexcept {
    const std::uint32_t c = RELOCO_TRY(try_constant(f_.instructions_[i].of, both.value));
    return become_with_flag(i, c, both.flag);
  }
  [[nodiscard]] bool become_with_flag(std::uint32_t i, std::uint32_t v, bool flag) noexcept {
    replaced_[std::size_t{f_.instructions_[i].first_result} + 1U] = flag ? true_ : false_;
    return becomes(i, v);
  }

  /** @brief Makes @p i another operation, which gives the same as before. */
  [[nodiscard]] reloco::result<bool> try_change(std::uint32_t i, opcode op, type of, std::uint8_t sub, std::uint32_t a,
                                                std::uint32_t b = none) noexcept {
    instruction in = f_.instructions_[i];
    const std::uint16_t count = b == none ? 1U : 2U;
    if (in.operand_count < count) {
      in.first_operand = static_cast<std::uint32_t>(f_.operands_.size());
      RELOCO_RETURN_IF_ERROR(f_.operands_.try_resize(f_.operands_.size() + count, 0U));
    }
    in.op = op;
    in.of = of;
    in.sub = sub;
    in.operand_count = count;
    f_.instructions_[i] = in;
    f_.operands_[in.first_operand] = a;
    if (b != none) {
      f_.operands_[std::size_t{in.first_operand} + 1U] = b;
    }
    changed_ = true;
    return true;
  }
  [[nodiscard]] reloco::result<bool> try_change(std::uint32_t i, int_op op, std::uint32_t a, std::uint32_t b) noexcept {
    return try_change(i, opcode::integer, type_of(a), static_cast<std::uint8_t>(op), a, b);
  }
  [[nodiscard]] reloco::result<bool> try_change(std::uint32_t i, int_op op, std::uint32_t a,
                                                std::uint64_t bits) noexcept {
    const std::uint32_t c = RELOCO_TRY(try_constant(type_of(a), bits));
    return try_change(i, op, a, c);
  }
  [[nodiscard]] reloco::result<bool> try_change(std::uint32_t i, int_cond cond, std::uint32_t a,
                                                std::uint64_t bits) noexcept {
    const std::uint32_t c = RELOCO_TRY(try_constant(type_of(a), bits));
    return try_change(i, opcode::icmp, type_of(a), static_cast<std::uint8_t>(cond), a, c);
  }

  /** @brief Improves @p i, whose operands are up to date. True if there may be more to do. */
  [[nodiscard]] reloco::result<bool> try_simplify(std::uint32_t i) noexcept {
    const instruction in = f_.instructions_[i];
    switch (in.op) {
    case opcode::integer:
      return try_simplify_integer(i, in);
    case opcode::unary:
      return try_simplify_unary(i, in);
    case opcode::icmp:
      return try_simplify_icmp(i, in);
    case opcode::overflow:
    case opcode::add_carry:
    case opcode::sub_borrow:
      return try_simplify_flagged(i, in);
    case opcode::select:
      return try_simplify_select(i, in);
    case opcode::zext:
    case opcode::sext:
    case opcode::trunc:
      return try_simplify_conversion(i, in);
    case opcode::ptrtoint:
    case opcode::inttoptr:
      return there_and_back(i, in);
    case opcode::ptradd:
    case opcode::ptradd_s:
      return try_simplify_ptradd(i, in);
    case opcode::load:
    case opcode::store:
    case opcode::atomic_load:
    case opcode::atomic_store:
    case opcode::atomic_rmw:
    case opcode::atomic_cmpxchg:
      simplify_access(i);
      return false;
    case opcode::detour:
      return word(in, 0) == true_ && becomes(i, word(in, 1));
    case opcode::guard:
      simplify_guard(i);
      return false;
    case opcode::br_if:
      simplify_branch(i);
      return false;
    case opcode::switch_:
      simplify_switch(i);
      return false;
    default:
      return false;
    }
  }

  [[nodiscard]] reloco::result<bool> try_simplify_integer(std::uint32_t i, const instruction &in) noexcept {
    const auto op = static_cast<int_op>(in.sub);
    const type t = in.of;
    const std::uint32_t a = word(in, 0);
    const std::uint32_t b = word(in, 1);
    const reloco::optional<std::uint64_t> x = bits_of(a);
    const reloco::optional<std::uint64_t> y = bits_of(b);
    if (x && y) {
      return try_become(i, eval(op, t, x.value(), y.value()));
    }
    if (is_commutative(op) && !y && (x || a > b)) {
      // One order, so that the same is found to be the same.
      f_.operands_[in.first_operand] = b;
      f_.operands_[std::size_t{in.first_operand} + 1U] = a;
      return x.has_value();
    }
    if (a == b) {
      switch (op) {
      case int_op::sub:
      case int_op::xor_:
      case int_op::urem:
      case int_op::srem:
        return try_become(i, 0);
      case int_op::and_:
      case int_op::or_:
      case int_op::umin:
      case int_op::umax:
      case int_op::smin:
      case int_op::smax:
        return becomes(i, a);
      default:
        return false;
      }
    }
    if (x) {
      return try_simplify_constant_first(i, op, x.value(), b);
    }
    return y ? try_simplify_constant_second(i, op, a, y.value()) : reloco::result<bool>(false);
  }

  [[nodiscard]] reloco::result<bool> try_simplify_constant_first(std::uint32_t i, int_op op, std::uint64_t c,
                                                                 std::uint32_t b) noexcept {
    if (c != 0U) {
      return false;
    }
    switch (op) {
    case int_op::sub:
      return try_change(i, opcode::unary, type_of(b), static_cast<std::uint8_t>(int_unary_op::neg), b);
    case int_op::urem:
    case int_op::srem:
    case int_op::shl:
    case int_op::lshr:
    case int_op::ashr:
    case int_op::rotl:
    case int_op::rotr:
      return try_become(i, 0);
    default:
      return false;
    }
  }

  [[nodiscard]] reloco::result<bool> try_simplify_constant_second(std::uint32_t i, int_op op, std::uint32_t a,
                                                                  std::uint64_t c) noexcept {
    const type t = type_of(a);
    const unsigned width = integer_bits(t);
    const std::uint64_t all = ~std::uint64_t{0} >> (64U - width);
    const std::uint64_t least = std::uint64_t{1} << (width - 1U);
    const std::uint64_t power = reloco::is_power_of_two(c) ? reloco::trailing_zeros(c) : 0U; // 0 is no use either way
    switch (op) {
    case int_op::add:
    case int_op::or_:
    case int_op::xor_:
    case int_op::umax:
      if (c == 0U) {
        return becomes(i, a);
      }
      if (c == all && (op == int_op::or_ || op == int_op::umax)) {
        return try_become(i, all);
      }
      return try_combine(i, op, a, c);
    case int_op::sub:
      return c == 0U ? reloco::result<bool>(becomes(i, a))
                     : try_change(i, int_op::add, a, eval(int_unary_op::neg, t, c));
    case int_op::and_:
    case int_op::umin:
      if (c == all) {
        return becomes(i, a);
      }
      return c == 0U ? try_become(i, 0) : try_combine(i, op, a, c);
    case int_op::mul:
      if (c <= 1U) {
        return c == 1U ? reloco::result<bool>(becomes(i, a)) : try_become(i, 0);
      }
      return power != 0U ? try_change(i, int_op::shl, a, power) : try_combine(i, op, a, c);
    case int_op::umulh:
      if (c <= 1U) {
        return try_become(i, 0);
      }
      return power != 0U ? try_change(i, int_op::lshr, a, width - power) : reloco::result<bool>(false);
    case int_op::udiv:
      if (c <= 1U) {
        return c == 1U ? reloco::result<bool>(becomes(i, a)) : try_become(i, all);
      }
      return power != 0U ? try_change(i, int_op::lshr, a, power) : reloco::result<bool>(false);
    case int_op::sdiv:
      if (c <= 1U) {
        return c == 1U ? reloco::result<bool>(becomes(i, a)) : try_become(i, all);
      }
      return c == all ? try_change(i, opcode::unary, t, static_cast<std::uint8_t>(int_unary_op::neg), a)
                      : reloco::result<bool>(false);
    case int_op::urem:
    case int_op::srem:
      if (c == 0U) {
        return becomes(i, a);
      }
      if (c == 1U || (op == int_op::srem && c == all)) {
        return try_become(i, 0);
      }
      return op == int_op::urem && power != 0U ? try_change(i, int_op::and_, a, c - 1U) : reloco::result<bool>(false);
    case int_op::shl:
    case int_op::lshr:
    case int_op::ashr:
    case int_op::rotl:
    case int_op::rotr:
      if (c % width == 0U) {
        return becomes(i, a);
      }
      return c >= width ? try_change(i, op, a, c % width) : reloco::result<bool>(false);
    case int_op::smin:
    case int_op::smax:
      if (c == least || c == all - least) {
        const bool lowest = c == least;
        return lowest == (op == int_op::smax) ? reloco::result<bool>(becomes(i, a)) : try_become(i, c);
      }
      return false;
    default:
      return false;
    }
  }

  /** @brief `(x op c1) op c2` is `x op (c1 op c2)`. */
  [[nodiscard]] reloco::result<bool> try_combine(std::uint32_t i, int_op op, std::uint32_t a,
                                                 std::uint64_t c) noexcept {
    if (op == int_op::xor_ && c == 1U && type_of(a) == type::i1) {
      const reloco::optional<instruction> compared = made_by(a, opcode::icmp);
      if (compared) {
        const instruction &old = compared.value();
        const int_cond cond = inverse(static_cast<int_cond>(old.sub));
        return try_change(i, opcode::icmp, old.of, static_cast<std::uint8_t>(cond), word(old, 0), word(old, 1));
      }
    }
    const reloco::optional<with_constant> inner = made_with_constant(a, op);
    if (!inner) {
      return false;
    }
    return try_change(i, op, inner.value().value, eval(op, type_of(a), inner.value().bits, c));
  }

  [[nodiscard]] reloco::result<bool> try_simplify_unary(std::uint32_t i, const instruction &in) noexcept {
    const auto op = static_cast<int_unary_op>(in.sub);
    const std::uint32_t a = word(in, 0);
    if (const reloco::optional<std::uint64_t> x = bits_of(a); x) {
      return try_become(i, eval(op, in.of, x.value()));
    }
    if (op == int_unary_op::not_ && in.of == type::i1) {
      return try_change(i, int_op::xor_, a, std::uint64_t{1});
    }
    const reloco::optional<instruction> inner = made_by(a, opcode::unary);
    const bool twice = op == int_unary_op::not_ || op == int_unary_op::neg || op == int_unary_op::bswap;
    return twice && inner && inner.value().sub == in.sub && becomes(i, word(inner.value(), 0));
  }

  [[nodiscard]] reloco::result<bool> try_simplify_icmp(std::uint32_t i, const instruction &in) noexcept {
    const auto cond = static_cast<int_cond>(in.sub);
    const std::uint32_t a = word(in, 0);
    const std::uint32_t b = word(in, 1);
    if (a == b) {
      return try_become(i, eval(cond, type::i32, 0, 0) ? 1U : 0U);
    }
    const reloco::optional<std::uint64_t> x = bits_of(a);
    const reloco::optional<std::uint64_t> y = bits_of(b);
    if (x && y && is_integer(in.of)) { // the size of a pointer depends on the target
      return try_become(i, eval(cond, in.of, x.value(), y.value()) ? 1U : 0U);
    }
    if (!y && (x || a > b)) {
      f_.instructions_[i].sub = static_cast<std::uint8_t>(mirrored(cond));
      f_.operands_[in.first_operand] = b;
      f_.operands_[std::size_t{in.first_operand} + 1U] = a;
      return x.has_value();
    }
    if (!y || !is_integer(in.of)) {
      return false;
    }
    return try_simplify_icmp_constant(i, cond, a, y.value());
  }

  [[nodiscard]] reloco::result<bool> try_simplify_icmp_constant(std::uint32_t i, int_cond cond, std::uint32_t a,
                                                                std::uint64_t c) noexcept {
    const type t = type_of(a);
    const std::uint64_t all = ~std::uint64_t{0} >> (64U - integer_bits(t));
    const std::uint64_t least = std::uint64_t{1} << (integer_bits(t) - 1U);
    switch (cond) {
    case int_cond::eq:
    case int_cond::ne:
      break;
    case int_cond::ult:
    case int_cond::uge:
      if (c <= 1U) {
        const bool below = cond == int_cond::ult;
        return c == 0U ? try_become(i, below ? 0U : 1U) : try_change(i, below ? int_cond::eq : int_cond::ne, a, 0U);
      }
      break;
    case int_cond::ule:
    case int_cond::ugt:
      if (c == 0U || c == all) {
        const bool below = cond == int_cond::ule;
        return c == all ? try_become(i, below ? 1U : 0U) : try_change(i, below ? int_cond::eq : int_cond::ne, a, 0U);
      }
      break;
    case int_cond::slt:
    case int_cond::sge:
      return c == least ? try_become(i, cond == int_cond::sge ? 1U : 0U) : reloco::result<bool>(false);
    default:
      return c == all - least ? try_become(i, cond == int_cond::sle ? 1U : 0U) : reloco::result<bool>(false);
    }
    if (const reloco::optional<instruction> widened = made_by(a, opcode::zext); widened) {
      const std::uint32_t narrow = word(widened.value(), 0);
      if (eval_zext(type_of(narrow), type_of(narrow), c) == c) {
        return try_change(i, cond, narrow, c);
      }
      return try_become(i, eval(cond, t, 0, c) ? 1U : 0U); // c is above all that it can be
    }
    return cond == int_cond::eq || cond == int_cond::ne ? try_simplify_equality(i, cond == int_cond::eq, a, c)
                                                        : reloco::result<bool>(false);
  }

  [[nodiscard]] reloco::result<bool> try_simplify_equality(std::uint32_t i, bool equal, std::uint32_t a,
                                                           std::uint64_t c) noexcept {
    const type t = type_of(a);
    if (t == type::i1) {
      return (c == 1U) == equal ? reloco::result<bool>(becomes(i, a))
                                : try_change(i, int_op::xor_, a, std::uint64_t{1});
    }
    const int_cond cond = equal ? int_cond::eq : int_cond::ne;
    if (const auto flipped = made_with_constant(a, int_op::xor_); flipped) {
      return try_change(i, cond, flipped.value().value, c ^ flipped.value().bits);
    }
    const reloco::optional<instruction> inner = made_by(a, opcode::integer);
    if (c == 0U && inner) {
      const instruction &old = inner.value();
      if (old.sub == static_cast<std::uint8_t>(int_op::sub) || old.sub == static_cast<std::uint8_t>(int_op::xor_)) {
        return try_change(i, opcode::icmp, t, static_cast<std::uint8_t>(cond), word(old, 0), word(old, 1));
      }
    }
    return false;
  }

  [[nodiscard]] reloco::result<bool> try_simplify_flagged(std::uint32_t i, const instruction &in) noexcept {
    const std::uint32_t a = word(in, 0);
    const std::uint32_t b = word(in, 1);
    const reloco::optional<std::uint64_t> x = bits_of(a);
    const reloco::optional<std::uint64_t> y = bits_of(b);
    if (in.op == opcode::overflow) {
      const auto op = static_cast<overflow_op>(in.sub);
      if (x && y) {
        return try_become(i, eval(op, in.of, x.value(), y.value()));
      }
      const bool adds = op == overflow_op::sadd || op == overflow_op::ssub;
      if (y && y.value() == (adds ? 0U : 1U) && op != overflow_op::smul) {
        return become_with_flag(i, a, false);
      }
      return x && op == overflow_op::sadd && x.value() == 0U && become_with_flag(i, b, false);
    }
    const std::uint32_t carry = word(in, 2);
    const bool adds = in.op == opcode::add_carry;
    if (x && y && is_constant(carry)) {
      return try_become(i, adds ? eval_add_carry(in.of, x.value(), y.value(), carry == true_)
                                : eval_sub_borrow(in.of, x.value(), y.value(), carry == true_));
    }
    if (carry == false_ && y && y.value() == 0U) {
      return become_with_flag(i, a, false);
    }
    return adds && carry == false_ && x && x.value() == 0U && become_with_flag(i, b, false);
  }

  [[nodiscard]] reloco::result<bool> try_simplify_select(std::uint32_t i, const instruction &in) noexcept {
    const std::uint32_t c = word(in, 0);
    const std::uint32_t a = word(in, 1);
    const std::uint32_t b = word(in, 2);
    if (is_constant(c) || a == b) {
      return becomes(i, c == false_ ? b : a);
    }
    const std::uint32_t other = opposite(c);
    if (other != none) {
      f_.operands_[in.first_operand] = other;
      f_.operands_[std::size_t{in.first_operand} + 1U] = b;
      f_.operands_[std::size_t{in.first_operand} + 2U] = a;
      changed_ = true;
      return true;
    }
    if (in.of != type::i1) {
      return false;
    }
    if (b == false_) {
      return a == true_ ? reloco::result<bool>(becomes(i, c)) : try_change(i, int_op::and_, c, a);
    }
    if (a == true_) {
      return try_change(i, int_op::or_, c, b);
    }
    return a == false_ && b == true_ ? try_change(i, int_op::xor_, c, std::uint64_t{1}) : reloco::result<bool>(false);
  }

  [[nodiscard]] reloco::result<bool> try_simplify_conversion(std::uint32_t i, const instruction &in) noexcept {
    const std::uint32_t a = word(in, 0);
    const type from = type_of(a);
    if (const reloco::optional<std::uint64_t> x = bits_of(a); x) {
      return try_become(i,
                        in.op == opcode::sext ? eval_sext(from, in.of, x.value()) : eval_zext(from, in.of, x.value()));
    }
    for (const opcode op : {opcode::zext, opcode::sext, opcode::trunc}) {
      const reloco::optional<instruction> inner = made_by(a, op);
      if (!inner) {
        continue;
      }
      const std::uint32_t source = word(inner.value(), 0);
      if (in.op == opcode::trunc) {
        if (type_of(source) == in.of) {
          return becomes(i, source);
        }
        const bool widens = integer_bits(type_of(source)) < integer_bits(in.of);
        return try_change(i, widens ? op : opcode::trunc, in.of, 0, source);
      }
      if (op == opcode::trunc) {
        if (in.op == opcode::zext && type_of(source) == in.of) {
          return try_change(i, int_op::and_, source, ~std::uint64_t{0} >> (64U - integer_bits(from)));
        }
      } else if (op == opcode::zext || in.op == opcode::sext) {
        return try_change(i, op, in.of, 0, source);
      }
    }
    return false;
  }

  [[nodiscard]] reloco::result<bool> try_simplify_ptradd(std::uint32_t i, const instruction &in) noexcept {
    const std::uint32_t base = word(in, 0);
    const std::uint32_t index = word(in, 1);
    if (const reloco::optional<std::uint64_t> n = bits_of(index); n && n.value() == 0U) {
      return becomes(i, base);
    }
    // The index is widened anyway.
    if (const reloco::optional<instruction> inner = made_by(index, opcode::zext); inner) {
      const std::uint32_t narrow = word(inner.value(), 0);
      return try_change(i, opcode::ptradd, type_of(narrow), 0, base, narrow);
    }
    const reloco::optional<instruction> inner = made_by(index, opcode::sext);
    if (inner && in.op == opcode::ptradd_s) {
      const std::uint32_t narrow = word(inner.value(), 0);
      return try_change(i, opcode::ptradd_s, type_of(narrow), 0, base, narrow);
    }
    return false;
  }

  /** @brief Undoes the opposite conversion, where that cannot have cut anything, however many bits an address has. */
  [[nodiscard]] bool there_and_back(std::uint32_t i, const instruction &in) noexcept {
    const bool to_number = in.op == opcode::ptrtoint;
    const reloco::optional<instruction> inner = made_by(word(in, 0), to_number ? opcode::inttoptr : opcode::ptrtoint);
    if (!inner || inner.value().of != in.of || (in.of == type::i64) == to_number) {
      return false;
    }
    return becomes(i, word(inner.value(), 0));
  }

  void simplify_access(std::uint32_t i) noexcept {
    instruction in = f_.instructions_[i];
    const std::uint32_t pointer = pointer_operand(in.op);
    if (in.flags.contains(attribute::has_slow) && word(in, std::size_t{pointer} + 1U) == true_) {
      in.flags.remove(attribute::has_slow);
      in.operand_count = static_cast<std::uint16_t>(pointer + 1U);
      f_.instructions_[i] = in;
      changed_ = true;
    }
    // Constant distances go into the access.
    for (const opcode op : {opcode::ptradd, opcode::ptradd_s}) {
      const reloco::optional<instruction> moved = made_by(word(in, pointer), op);
      const reloco::optional<std::uint64_t> index =
          moved ? bits_of(word(moved.value(), 1)) : reloco::optional<std::uint64_t>();
      if (!index) {
        continue;
      }
      const type t = moved.value().of;
      // An i64 has the size of the pointer, or is cut to it: its sign may be used in any case.
      const std::uint64_t wide =
          op == opcode::ptradd_s && t != type::i64 ? eval_sext(t, type::i64, index.value()) : index.value();
      const auto distance = static_cast<std::int64_t>(wide);
      constexpr std::int64_t most = 0x7FFFFFFF;
      if (distance < -most || distance > most) {
        return;
      }
      const std::int64_t offset = distance + static_cast<std::int32_t>(word(in, 1));
      if (offset < -most || offset > most) {
        return;
      }
      f_.operands_[std::size_t{in.first_operand} + 1U] = static_cast<std::uint32_t>(static_cast<std::int32_t>(offset));
      f_.operands_[std::size_t{in.first_operand} + pointer] = word(moved.value(), 0);
      changed_ = true;
      return;
    }
  }

  void simplify_guard(std::uint32_t i) noexcept {
    instruction in = f_.instructions_[i];
    if (word(in, 0) == true_) {
      remove(i);
    } else if (word(in, 0) == false_ && is_normal(in.parent)) {
      in.op = opcode::br;
      in.of = type::i32;
      in.first_operand += 1U;
      in.operand_count = static_cast<std::uint16_t>(in.operand_count - 1U);
      for (std::uint32_t k = in.next; k != none; k = next(k)) {
        remove(k);
      }
      in.next = none;
      f_.instructions_[i] = in;
      f_.blocks_[in.parent].last = i;
      changed_ = true;
    }
  }

  void simplify_branch(std::uint32_t i) noexcept {
    instruction in = f_.instructions_[i];
    const std::uint32_t first = 2U + word(in, 2);
    const std::uint32_t second = 2U + word(in, std::size_t{first} + 2U);
    bool same_way = first == second;
    for (std::uint32_t k = 0; same_way && k < first; ++k) {
      same_way = word(in, 1U + std::size_t{k}) == word(in, 1U + std::size_t{first} + k);
    }
    if (!is_constant(word(in, 0)) && !same_way) {
      return;
    }
    const bool other = word(in, 0) == false_;
    in.op = opcode::br;
    in.of = type::i32;
    in.first_operand += other ? 1U + first : 1U;
    in.operand_count = static_cast<std::uint16_t>(other ? second : first);
    f_.instructions_[i] = in;
    changed_ = true;
  }

  /** @brief Whether the targets that are the operands @p a and @p b of @p in are the same, with the same arguments. */
  [[nodiscard]] bool same_target(const instruction &in, std::size_t a, std::size_t b) const noexcept {
    const std::size_t count = 2U + std::size_t{word(in, a + 1U)};
    for (std::size_t k = 0; k < count; ++k) {
      if (word(in, a + k) != word(in, b + k)) {
        return false; // the second of these is the number of arguments
      }
    }
    return true;
  }

  /** @brief A switch of a constant, or that always goes the same way, is a `br`. */
  void simplify_switch(std::uint32_t i) noexcept {
    instruction in = f_.instructions_[i];
    const reloco::span<const std::uint32_t> words = f_.operands(in);
    const reloco::optional<std::uint64_t> known = bits_of(words[0]);
    std::size_t to = 1;
    bool same_way = true;
    for (std::size_t at = next_case(words, 1); at < words.size(); at = next_case(words, at)) {
      same_way = same_way && same_target(in, 1, at);
      if (known && case_number(words, at) == known.value()) {
        to = at;
      }
    }
    if (!known && !same_way) {
      return;
    }
    in.op = opcode::br;
    in.of = type::i32;
    in.operand_count = static_cast<std::uint16_t>(2U + words[to + 1U]);
    in.first_operand += static_cast<std::uint32_t>(to);
    f_.instructions_[i] = in;
    changed_ = true;
  }

  // Step 2, continued: what was computed, tested, loaded or stored before.

  [[nodiscard]] reloco::result<void> try_reuse(const dominators &tree, std::uint32_t i, std::uint32_t b) noexcept {
    const instruction in = f_.instructions_[i];
    switch (in.op) {
    case opcode::load:
      return try_reuse_load(i, in);
    case opcode::store:
      return try_reuse_store(i, in);
    case opcode::detour:
      forget(effects_[word(in, 2)]);
      return {};
    case opcode::atomic_load:
    case opcode::atomic_store:
    case opcode::atomic_rmw:
    case opcode::atomic_cmpxchg:
    case opcode::fence:
      forget(writes_of(m_, f_, in, read_only_));
      if (in.flags.contains(attribute::has_slow)) {
        forget(effects_[word(in, first_target(in))]);
      }
      return {};
    case opcode::stack_slot: // each is another one
      return {};
    case opcode::guard:
      learn(word(in, 0), b, true);
      return {};
    case opcode::call:
    case opcode::call_indirect:
      if (!m_.symbols_[word(in, 0)].touches.pure()) {
        forget(writes_of(m_, f_, in, read_only_));
        return {};
      }
      if (in.result_count == 0U) {
        remove(i);
        return {};
      }
      break;
    default:
      if (in.op == opcode::source || is_terminator(in.op)) {
        return {};
      }
      break;
    }
    const std::uint32_t hash = hash_of(in.first_result);
    const std::size_t at = entry_for(in.first_result, hash);
    const std::uint32_t before = at < table_.size() ? table_[at].value : none;
    if (before == none || !available(tree, before, b)) {
      set_entry(at, hash, in.first_result);
    } else {
      for (std::uint32_t k = 0; k < in.result_count; ++k) {
        replaced_[std::size_t{in.first_result} + k] = before + k;
      }
      remove(i);
    }
    return {};
  }

  /** @brief Drops the facts that @p stale is true for. */
  template <class Stale> void forget_if(Stale &&stale) noexcept {
    std::size_t kept = 0;
    for (std::size_t k = 0; k < facts_.size(); ++k) {
      const fact each = facts_[k];
      if (!stale(each)) {
        facts_[kept++] = each;
      }
    }
    facts_.truncate(kept);
  }
  /** @brief Something may have written the regions @p written. */
  void forget(std::uint64_t written) noexcept {
    if (written != 0U) {
      forget_if([&](const fact &each) { return ((written >> each.at.where) & 1U) != 0U; });
    }
  }
  [[nodiscard]] std::uint32_t remembered(const cell &at) const noexcept {
    for (std::size_t k = 0; k < facts_.size(); ++k) {
      if (same_cell(facts_[k].at, at)) {
        return facts_[k].value;
      }
    }
    return none;
  }
  [[nodiscard]] reloco::result<void> try_remember(const cell &at, std::uint32_t v) noexcept {
    if (facts_.size() >= most_facts) {
      const fact oldest = facts_[0];
      forget_if([&](const fact &each) { return same_cell(each.at, oldest.at); });
    }
    return facts_.try_push_back(fact{at, v});
  }

  [[nodiscard]] reloco::result<void> try_reuse_load(std::uint32_t i, const instruction &in) noexcept {
    if (in.flags.contains(attribute::has_slow)) {
      forget(effects_[word(in, 4)]);
      return {};
    }
    if (in.flags.contains(attribute::volatile_)) {
      return {};
    }
    const cell at = cell_of(f_, in);
    const std::uint32_t v = remembered(at);
    if (v != none) {
      static_cast<void>(becomes(i, v));
      return {};
    }
    return try_remember(at, in.first_result);
  }

  [[nodiscard]] reloco::result<void> try_reuse_store(std::uint32_t i, const instruction &in) noexcept {
    const cell at = cell_of(f_, in);
    const bool plain = !in.flags.intersects(attribute::has_slow | attribute::volatile_);
    if (plain && remembered(at) == word(in, 2)) {
      remove(i);
      return {};
    }
    forget_if([&](const fact &each) { return may_touch(each.at, at); });
    if (in.flags.contains(attribute::has_slow)) {
      forget(effects_[word(in, 5)]);
    }
    return plain ? try_remember(at, word(in, 2)) : reloco::result<void>();
  }

  /** @brief Starts @p b with the facts that hold on all ways to it. */
  [[nodiscard]] reloco::result<void> try_enter_memory(const dominators &tree, std::uint32_t b) noexcept {
    facts_.clear();
    if (b == 0U || !is_normal(b)) {
      return {};
    }
    bool first = true;
    bool loop = false;
    for (std::uint32_t e = last_edge_[b]; e != none; e = edges_[e].next) {
      if (!exists(edges_[e])) {
        continue;
      }
      const std::uint32_t from = f_.instructions_[edges_[e].from].parent;
      if (!visited(from)) {
        loop = true;
        continue;
      }
      const range there = saved_at_[from];
      if (first) {
        first = false;
        for (std::uint32_t k = 0; k < there.count; ++k) {
          const fact each = saved_[std::size_t{there.first} + k];
          RELOCO_RETURN_IF_ERROR(facts_.try_push_back(each));
        }
        continue;
      }
      keep_saved(there);
    }
    if (loop) {
      forget(loops_.regular() ? loops_.writes(b) : all_writes_);
    }
    keep_available(tree, b);
    return {};
  }
  void keep_saved(range there) noexcept {
    std::size_t kept = 0;
    for (std::size_t k = 0; k < facts_.size(); ++k) {
      const fact each = facts_[k];
      if (is_saved(there, each)) {
        facts_[kept++] = each;
      }
    }
    facts_.truncate(kept);
  }
  /** @brief Drops the facts about values that may not be defined on every way to @p b. */
  void keep_available(const dominators &tree, std::uint32_t b) noexcept {
    std::size_t kept = 0;
    for (std::size_t k = 0; k < facts_.size(); ++k) {
      const fact each = facts_[k];
      if (available(tree, each.value, b) && available(tree, each.at.base, b)) {
        facts_[kept++] = each;
      }
    }
    facts_.truncate(kept);
  }
  [[nodiscard]] bool is_saved(range there, const fact &wanted) const noexcept {
    for (std::uint32_t k = 0; k < there.count; ++k) {
      const fact each = saved_[std::size_t{there.first} + k];
      if (each.value == wanted.value && same_cell(each.at, wanted.at)) {
        return true;
      }
    }
    return false;
  }

  // Step 3: fewer jumps.

  /** @brief A parameter of @p b still matters. */
  [[nodiscard]] bool has_parameters(std::uint32_t b) const noexcept {
    const block_info info = f_.blocks_[b];
    for (std::uint32_t k = 0; k < info.shape.parameter_count; ++k) {
      const std::uint32_t p = info.first_parameter + k;
      if (replaced_[p] == p) {
        return true;
      }
    }
    return false;
  }

  /** @brief If @p b does nothing but go on, the branch at its end. */
  [[nodiscard]] reloco::optional<instruction> only_goes_on(std::uint32_t b) const noexcept {
    std::uint32_t i = f_.blocks_[b].first;
    while (gone(i) || f_.instructions_[i].op == opcode::source) {
      i = next(i);
    }
    const instruction in = f_.instructions_[i];
    if (b == 0U || !is_normal(b) || in.op != opcode::br || word(in, 0) == b || has_parameters(b)) {
      return reloco::nullopt;
    }
    return in;
  }

  /** @brief Appends the target that is the operand @p at of @p in to `words_`, or where that one leads. */
  [[nodiscard]] reloco::result<bool> try_follow(instruction in, std::size_t at) noexcept {
    const reloco::optional<instruction> through = only_goes_on(word(in, at));
    if (through) {
      in = through.value(); // its arguments are defined above that block, and so on every way to it
      at = 0;
    }
    const std::size_t count = 2U + std::size_t{word(in, at + 1U)};
    for (std::size_t k = 0; k < count; ++k) {
      const std::uint32_t w = word(in, at + k);
      RELOCO_RETURN_IF_ERROR(words_.try_push_back(w));
    }
    return through.has_value();
  }

  /** @brief Makes the branch at the end of @p b skip empty blocks, and test a condition rather than its opposite. */
  [[nodiscard]] reloco::result<void> try_shorten(std::uint32_t b) noexcept {
    const std::uint32_t i = f_.blocks_[b].last;
    instruction in = f_.instructions_[i];
    if (in.op != opcode::br && in.op != opcode::br_if && in.op != opcode::switch_) {
      return {};
    }
    words_.clear();
    bool better = false;
    if (in.op == opcode::br) {
      better = RELOCO_TRY(try_follow(in, 0));
    } else if (in.op == opcode::switch_) {
      RELOCO_RETURN_IF_ERROR(words_.try_push_back(word(in, 0)));
      better = RELOCO_TRY(try_follow(in, 1));
      for (std::size_t at = next_case(f_.operands(in), 1); at < in.operand_count; at = next_case(f_.operands(in), at)) {
        RELOCO_RETURN_IF_ERROR(words_.try_push_back(word(in, at - 2U)));
        RELOCO_RETURN_IF_ERROR(words_.try_push_back(word(in, at - 1U)));
        const bool one = RELOCO_TRY(try_follow(in, at));
        better = better || one;
      }
    } else {
      const std::uint32_t other = opposite(word(in, 0));
      const std::size_t second = 3U + std::size_t{word(in, 2)};
      RELOCO_RETURN_IF_ERROR(words_.try_push_back(other == none ? word(in, 0) : other));
      const bool one = RELOCO_TRY(try_follow(in, other == none ? 1U : second));
      const bool two = RELOCO_TRY(try_follow(in, other == none ? second : 1U));
      better = one || two || other != none;
    }
    if (!better || words_.size() > 0xFFFFU) {
      return {};
    }
    in.first_operand = static_cast<std::uint32_t>(f_.operands_.size());
    in.operand_count = static_cast<std::uint16_t>(words_.size());
    RELOCO_RETURN_IF_ERROR(f_.operands_.try_append(reloco::span<const std::uint32_t>(words_)));
    f_.instructions_[i] = in;
    changed_ = true;
    return {};
  }

  /** @brief @p b is a block of the result. */
  [[nodiscard]] bool emitted(std::uint32_t b) const noexcept { return reached_[b] && !left_[b]; }

  /** @brief Appends to @p b the blocks that only follow it. */
  void merge(std::uint32_t b) noexcept {
    for (;;) {
      const std::uint32_t last = f_.blocks_[b].last;
      const instruction in = f_.instructions_[last];
      if (in.op != opcode::br) {
        return;
      }
      const std::uint32_t to = word(in, 0);
      if (to == 0U || to == b || !is_normal(to) || has_parameters(to) || only_edge(to) == none) {
        return;
      }
      remove(last);
      f_.instructions_[last].next = f_.blocks_[to].first;
      for (std::uint32_t i = f_.blocks_[to].first; i != none; i = next(i)) {
        if (!gone(i)) {
          f_.instructions_[i].parent = b;
        }
      }
      f_.blocks_[b].last = f_.blocks_[to].last;
      reached_[to] = false;
    }
  }

  // Step 4: what nothing needs.

  /** @brief Removes stores of @p b that a later one overwrites before anything can read them. */
  [[nodiscard]] reloco::result<void> try_drop_stores(std::uint32_t b) noexcept {
    stack_.clear();
    for (std::uint32_t i = f_.blocks_[b].first; i != none; i = next(i)) {
      const opcode op = f_.instructions_[i].op;
      const bool matters = op == opcode::store || is_atomic(op) || op == opcode::fence || op == opcode::load ||
                           is_call(op) || op == opcode::guard || op == opcode::detour;
      if (matters && !gone(i)) {
        RELOCO_RETURN_IF_ERROR(stack_.try_push_back(i));
      }
    }
    pending_.clear();
    for (std::size_t k = stack_.size(); k-- > 0U;) {
      const std::uint32_t i = stack_[k];
      const instruction in = f_.instructions_[i];
      if (is_call(in.op)) {
        const std::uint64_t reads = m_.symbols_[word(in, 0)].touches.reads;
        expect_if([&](const cell &each) { return ((reads >> each.where) & 1U) == 0U; });
      } else if (in.op == opcode::guard || in.op == opcode::detour || in.flags.contains(attribute::has_slow)) {
        pending_.clear(); // the function may end there, with the memory as it is
      } else if (is_atomic(in.op) || in.op == opcode::fence) {
        const std::uint64_t touched = touched_by_atomic(m_, f_, in);
        expect_if([&](const cell &each) { return ((touched >> each.where) & 1U) == 0U; });
      } else if (in.op == opcode::load) {
        const cell at = cell_of(f_, in);
        expect_if([&](const cell &each) { return !may_touch(each, at); });
      } else {
        RELOCO_RETURN_IF_ERROR(try_drop_store(i, in));
      }
    }
    return {};
  }
  [[nodiscard]] reloco::result<void> try_drop_store(std::uint32_t i, const instruction &in) noexcept {
    const cell at = cell_of(f_, in);
    for (std::size_t k = 0; k < pending_.size(); ++k) {
      if (is_inside(at, pending_[k]) && !in.flags.contains(attribute::volatile_)) {
        remove(i);
        return {};
      }
    }
    return pending_.size() < most_facts ? pending_.try_push_back(at) : reloco::result<void>();
  }
  /** @brief Keeps only those that @p still is true for. */
  template <class Still> void expect_if(Still &&still) noexcept {
    std::size_t kept = 0;
    for (std::size_t k = 0; k < pending_.size(); ++k) {
      const cell each = pending_[k];
      if (still(each)) {
        pending_[kept++] = each;
      }
    }
    pending_.truncate(kept);
  }

  /** @brief @p in does more than give its results. */
  [[nodiscard]] bool has_effect(const instruction &in) const noexcept {
    switch (in.op) {
    case opcode::load:
      return in.flags.intersects(attribute::volatile_ | attribute::has_slow);
    case opcode::call:
    case opcode::call_indirect:
      return !m_.symbols_[word(in, 0)].touches.pure();
    default:
      return in.op == opcode::store || in.op >= opcode::detour;
    }
  }

  [[nodiscard]] reloco::result<void> try_mark_value(std::uint32_t v) noexcept {
    if (live_values_[v]) {
      return {};
    }
    live_values_[v] = true;
    return stack_.try_push_back(v);
  }

  /** @brief Marks what @p i uses. The arguments of a target count only if the parameter is used. */
  [[nodiscard]] reloco::result<void> try_mark_instruction(std::uint32_t i) noexcept {
    if (live_instructions_[i]) {
      return {};
    }
    live_instructions_[i] = true;
    const instruction in = f_.instructions_[i];
    reloco::result<void> done;
    std::size_t arguments = 0; // where those of the last target end
    std::size_t parameter = 0; // what the next of them is given to
    visit_operand_places(
        f_.operands(in), in,
        [&](std::size_t at) {
          if (done && (at >= arguments || live_values_[parameter])) {
            done = try_mark_value(word(in, at));
          }
          ++parameter;
        },
        [&](std::size_t at) {
          arguments = at + 2U + word(in, at + 1U);
          parameter = f_.blocks_[word(in, at)].first_parameter;
        });
    return done;
  }

  /** @brief A value that is used needs what defines it. */
  [[nodiscard]] reloco::result<void> try_mark_definition(std::uint32_t v) noexcept {
    const value_info info = f_.values_[v];
    if (info.kind == value_kind::result) {
      return try_mark_instruction(info.definition);
    }
    if (info.kind == value_kind::constant || info.definition == 0U) {
      return {};
    }
    const std::uint32_t k = v - f_.blocks_[info.definition].first_parameter;
    for (std::uint32_t e = last_edge_[info.definition]; e != none; e = edges_[e].next) {
      if (exists(edges_[e])) {
        const std::uint32_t passed = f_.operands_[std::size_t{edges_[e].at} + 2U + k];
        RELOCO_RETURN_IF_ERROR(try_mark_value(passed));
      }
    }
    return {};
  }

  [[nodiscard]] reloco::result<void> try_mark() noexcept {
    live_values_.clear();
    live_instructions_.clear();
    RELOCO_RETURN_IF_ERROR(live_values_.try_resize(f_.values_.size(), false));
    RELOCO_RETURN_IF_ERROR(live_instructions_.try_resize(f_.instructions_.size(), false));
    stack_.clear();
    for (std::size_t n = 0; n < order_.size(); ++n) {
      if (!emitted(order_[n])) {
        continue;
      }
      for (std::uint32_t i = f_.blocks_[order_[n]].first; i != none; i = next(i)) {
        if (!gone(i) && has_effect(f_.instructions_[i])) {
          RELOCO_RETURN_IF_ERROR(try_mark_instruction(i));
        }
      }
    }
    while (!stack_.empty()) {
      const std::uint32_t v = stack_[stack_.size() - 1U];
      RELOCO_RETURN_IF_ERROR(stack_.try_pop_back());
      RELOCO_RETURN_IF_ERROR(try_mark_definition(v));
    }
    for (std::size_t n = 0; n < order_.size(); ++n) {
      if (emitted(order_[n])) {
        sweep(order_[n]);
      }
    }
    return {};
  }

  /** @brief Removes what is not marked in @p b, and source positions that no instruction has. */
  void sweep(std::uint32_t b) noexcept {
    const block_info info = f_.blocks_[b];
    for (std::uint32_t k = 0; b != 0U && k < info.shape.parameter_count; ++k) {
      changed_ = changed_ || !live_values_[std::size_t{info.first_parameter} + k];
    }
    std::uint32_t unused = none; // a position that nothing has followed yet
    reloco::optional<std::uint32_t> position;
    for (std::uint32_t i = info.first; i != none; i = next(i)) {
      if (gone(i)) {
        continue;
      }
      const instruction in = f_.instructions_[i];
      if (!live_instructions_[i]) {
        remove(i);
      } else if (in.op != opcode::source) {
        if (unused != none) {
          position = word(f_.instructions_[unused], 0);
        }
        unused = none;
      } else {
        if (unused != none) {
          remove(unused);
        }
        unused = i;
        if (position && position.value() == word(in, 0)) {
          remove(i);
          unused = none;
        }
      }
    }
  }

  /** @brief An operation with a flag that nothing uses is the one without. */
  void simplify_unused_flags() noexcept {
    for (std::size_t i = 0; i < f_.instructions_.size(); ++i) {
      instruction in = f_.instructions_[i];
      const bool flagged = in.op == opcode::overflow || in.op == opcode::add_carry || in.op == opcode::sub_borrow;
      if (in.parent == none || !live_instructions_[i] || !flagged || live_values_[std::size_t{in.first_result} + 1U] ||
          (in.op != opcode::overflow && word(in, 2) != false_)) {
        continue;
      }
      int_op op = in.op == opcode::add_carry ? int_op::add : int_op::sub;
      if (in.op == opcode::overflow) {
        const auto old = static_cast<overflow_op>(in.sub);
        op = old == overflow_op::sadd ? int_op::add : old == overflow_op::ssub ? int_op::sub : int_op::mul;
      }
      in.op = opcode::integer;
      in.sub = static_cast<std::uint8_t>(op);
      in.operand_count = 2;
      in.result_count = 1;
      f_.instructions_[i] = in;
      changed_ = true;
    }
  }

  // Step 5: a new function from what is left, with everything in order.

  [[nodiscard]] reloco::result<void> try_rebuild() noexcept {
    function made(alloc_, f_.self());
    // From here on, `replaced_` has the new number of a value, and `last_edge_` that of a block.
    for (std::uint32_t v = 0; v < f_.values_.size(); ++v) {
      const value_info info = f_.values_[v];
      replaced_[v] = none;
      if (live_values_[v] && info.kind == value_kind::constant) {
        const auto definition = static_cast<std::uint32_t>(made.constants_.size());
        RELOCO_RETURN_IF_ERROR(made.constants_.try_push_back(f_.constants_[info.definition]));
        RELOCO_RETURN_IF_ERROR(try_renumber(made, v, definition));
      }
    }
    std::uint32_t count = 0;
    for (std::size_t n = 0; n < order_.size(); ++n) {
      if (emitted(order_[n])) {
        RELOCO_RETURN_IF_ERROR(try_rebuild_block(made, order_[n]));
        for (std::uint32_t i = f_.blocks_[order_[n]].first; i != none; i = next(i)) {
          const instruction in = f_.instructions_[i];
          for (std::uint32_t k = 0; !gone(i) && k < in.result_count; ++k) {
            RELOCO_RETURN_IF_ERROR(try_renumber(made, in.first_result + k, count));
          }
          count += gone(i) ? 0U : 1U;
        }
      }
    }
    for (std::size_t n = 0; n < order_.size(); ++n) {
      if (!emitted(order_[n])) {
        continue;
      }
      for (std::uint32_t i = f_.blocks_[order_[n]].first; i != none; i = next(i)) {
        if (!gone(i)) {
          RELOCO_RETURN_IF_ERROR(try_rebuild_instruction(made, i));
        }
      }
    }
    f_ = std::move(made);
    return {};
  }

  /** @brief Adds the value @p v, defined by @p definition. */
  [[nodiscard]] reloco::result<void> try_renumber(function &made, std::uint32_t v, std::uint32_t definition) noexcept {
    const value_info info = f_.values_[v];
    replaced_[v] = static_cast<std::uint32_t>(made.values_.size());
    return made.try_add_value(info.kind, info.of, definition);
  }

  [[nodiscard]] reloco::result<void> try_rebuild_block(function &made, std::uint32_t b) noexcept {
    const auto index = static_cast<std::uint32_t>(made.blocks_.size());
    block_info info = f_.blocks_[b];
    const std::uint32_t first = info.first_parameter;
    const std::uint32_t count = info.shape.parameter_count;
    info.first = none;
    info.last = none;
    info.first_parameter = static_cast<std::uint32_t>(made.values_.size());
    types_count_ = 0;
    for (std::uint32_t k = 0; k < count; ++k) {
      if (b == 0U || live_values_[std::size_t{first} + k]) {
        types_[types_count_++] = type_of(first + k);
        RELOCO_RETURN_IF_ERROR(try_renumber(made, first + k, index));
      }
    }
    if (types_count_ < count) {
      const reloco::span<const type> parameters = reloco::span<const type>(types_).subspan(0, types_count_);
      const reloco::array<type, 2> results = detail::results_of(m_, info.shape);
      info.shape = RELOCO_TRY(
          m_.try_add_signature(parameters, reloco::span<const type>(results).subspan(0, info.shape.result_count)));
    }
    last_edge_[b] = index;
    return made.blocks_.try_push_back(info);
  }

  [[nodiscard]] reloco::result<void> try_rebuild_instruction(function &made, std::uint32_t i) noexcept {
    instruction in = f_.instructions_[i];
    // The words as they are, then values and blocks by their new numbers, without the arguments that nothing uses.
    words_.clear();
    for (std::size_t k = 0; k < in.operand_count; ++k) {
      const std::uint32_t w = word(in, k);
      RELOCO_RETURN_IF_ERROR(words_.try_push_back(w));
    }
    dropped_.clear();
    reloco::result<void> kept;
    std::size_t arguments = 0;
    std::size_t parameter = 0;
    std::size_t counted = 0; // where the number of arguments is
    visit_operand_places(
        f_.operands(in), in,
        [&](std::size_t at) {
          const bool passed = at < arguments;
          if (passed && !live_values_[parameter]) {
            if (kept) {
              kept = dropped_.try_push_back(static_cast<std::uint32_t>(at));
            }
            --words_[counted];
          } else {
            words_[at] = replaced_[words_[at]];
          }
          ++parameter;
        },
        [&](std::size_t at) {
          const std::uint32_t to = words_[at];
          words_[at] = last_edge_[to];
          counted = at + 1U;
          arguments = at + 2U + words_[counted];
          parameter = f_.blocks_[to].first_parameter;
        });
    RELOCO_RETURN_IF_ERROR(kept);
    in.first_operand = static_cast<std::uint32_t>(made.operands_.size());
    std::size_t skipped = 0; // the places in `dropped_` ascend
    for (std::size_t k = 0; k < words_.size(); ++k) {
      if (skipped < dropped_.size() && dropped_[skipped] == k) {
        ++skipped;
      } else {
        RELOCO_RETURN_IF_ERROR(made.operands_.try_push_back(words_[k]));
      }
    }
    in.operand_count = static_cast<std::uint16_t>(made.operands_.size() - in.first_operand);
    in.first_result =
        in.result_count == 0U ? static_cast<std::uint32_t>(made.values_.size()) : replaced_[in.first_result];
    in.next = none;
    in.parent = static_cast<std::uint32_t>(last_edge_[in.parent]);
    return made.try_append(in);
  }

  module &m_;
  reloco::allocator_ref alloc_;
  function f_; ///< What is worked on.
  bool changed_ = false;
  std::uint64_t read_only_ = 0;  ///< Regions, one bit each.
  std::uint64_t all_writes_ = 0; ///< Those that anything in the function may write.
  std::uint32_t true_ = none;
  std::uint32_t false_ = none;
  std::size_t types_count_ = 0;
  reloco::array<type, 256> types_{};        ///< As many as a block can have parameters.
  reloco::vector<std::uint32_t> last_edge_; ///< By block, of the list of edges to it.
  reloco::vector<edge> edges_;
  reloco::vector<std::uint32_t> order_;
  reloco::vector<bool> reached_;          ///< By block, like the next two.
  reloco::vector<bool> left_;             ///< Found to be unreachable after all.
  reloco::vector<std::uint64_t> effects_; ///< The regions that it may write.
  reloco::vector<std::uint32_t> stack_;
  reloco::vector<std::uint32_t> replaced_; ///< By value: the one to use instead, or itself.
  reloco::vector<knowledge> known_;        ///< By value of type `i1`.
  reloco::vector<table_entry> table_;      ///< Constants and results of instructions, by hash.
  reloco::vector<fact> facts_;             ///< What is in memory at the place we are at.
  reloco::vector<fact> saved_;             ///< The same at the ends of blocks.
  reloco::vector<range> saved_at_;         ///< By block, its part of `saved_`.
  loop_tree loops_;
  reloco::vector<std::uint32_t> words_;
  reloco::vector<std::uint32_t> dropped_; ///< Which of `words_` nothing uses.
  reloco::vector<cell> pending_;          ///< Will be overwritten, and not read before.
  reloco::vector<bool> live_values_;
  reloco::vector<bool> live_instructions_;
};

} // namespace detail

MICROJIT_API reloco::expected<void, problem> try_optimize(module &m, symbol which, reloco::allocator_ref alloc,
                                                          const optimizer_options &options) noexcept {
  if (which.index >= m.symbols().size() || !has_body(m.symbols()[which.index].kind)) {
    return reloco::unexpected(problem{reloco::error::invalid_argument, "not a function of this module"});
  }
  const auto fine = verify(m, m.functions()[m.symbols()[which.index].body], alloc);
  if (!fine) {
    return reloco::unexpected(fine.error());
  }
  detail::function_optimizer work(m, which, alloc);
  const auto done = work.try_run(options);
  if (!done) {
    return reloco::unexpected(problem{done.error(), "out of memory"});
  }
  return {};
}

MICROJIT_API reloco::expected<void, problem> try_optimize(module &m, reloco::allocator_ref alloc,
                                                          const optimizer_options &options) noexcept {
  for (std::uint32_t s = 0; s < m.symbols().size(); ++s) {
    if (has_body(m.symbols()[s].kind)) {
      const auto done = try_optimize(m, symbol{s}, alloc, options);
      if (!done) {
        return reloco::unexpected(done.error());
      }
    }
  }
  return {};
}
