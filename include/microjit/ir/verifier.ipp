// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file verifier.ipp
 * @brief Out-of-line bodies for `verifier.hpp`, which includes this inside `namespace microjit::ir`.
 */

namespace detail {

/** @brief Reads the operands of one instruction in order, and remembers the first thing that is wrong. */
class RELOCO_POINTER operand_checker {
public:
  operand_checker(const module &m RELOCO_LIFETIMEBOUND, const function &f RELOCO_LIFETIMEBOUND,
                  const instruction &in) noexcept
      : m_(m), f_(f), words_(f.operands(in)) {}

  void require(bool holds, const char *RELOCO_STATIC_STR message) noexcept {
    if (!holds && message_ == nullptr) {
      message_ = message;
    }
  }

  void integers_only(type t) noexcept { require(is_integer(t), "the operation is for integers"); }
  void results(bool match) noexcept { require(match, "the results have the wrong types"); }

  [[nodiscard]] std::uint32_t word() noexcept {
    if (at_ >= words_.size()) {
      require(false, "too few operands");
      return handle<void>::none;
    }
    return words_[at_++];
  }

  void value_of(type expected) noexcept {
    const std::uint32_t index = word();
    if (index >= f_.values().size()) {
      require(false, "an operand is not a value of this function");
      return;
    }
    require(f_.values()[index].of == expected, "an operand has the wrong type");
  }

  /** @brief @p after more operands follow the values. */
  void values_of(reloco::span<const type> expected, std::size_t after = 0) noexcept {
    const std::size_t left = words_.size() - at_;
    require(left >= after && left - after == expected.size(), "the number of values does not match");
    for (std::size_t i = 0; i < expected.size() && ok(); ++i) {
      value_of(expected[i]);
    }
  }

  /** @brief A block and its arguments. Empty if it is no block, which has been reported then. */
  [[nodiscard]] reloco::optional<block_info> target() noexcept {
    const std::uint32_t index = word();
    const std::uint32_t count = word();
    if (index >= f_.blocks().size()) {
      require(false, "a target is not a block of this function");
      return reloco::nullopt;
    }
    const block_info b = f_.blocks()[index];
    require(index != 0U, "the entry block cannot be a target");
    require(count == b.shape.parameter_count, "a block is given the wrong number of arguments");
    const reloco::span<const type> expected = m_.parameters(b.shape);
    for (std::size_t i = 0; i < expected.size() && ok(); ++i) {
      value_of(expected[i]);
    }
    return b;
  }

  /** @brief The target of a branch. */
  void branch() noexcept {
    const reloco::optional<block_info> b = target();
    require(!b || b.value().kind != block_kind::slow, "a slow block is not entered by a branch or guard");
  }

  /** @brief The target of a guard. */
  void leave() noexcept {
    const reloco::optional<block_info> b = target();
    require(!b || b.value().kind == block_kind::exit, "a guard needs an exit block");
  }

  /** @brief A slow block that gives values of the types @p results. */
  void slow(reloco::span<const type> results) noexcept {
    const reloco::optional<block_info> b = target();
    if (!b) {
      return;
    }
    require(b.value().kind == block_kind::slow, "the target must be a slow block");
    require(same_types(m_.results(b.value().shape), results), "the slow block has other results");
  }

  [[nodiscard]] bool ok() const noexcept { return message_ == nullptr; }
  [[nodiscard]] bool at_end() const noexcept { return at_ >= words_.size(); }
  [[nodiscard]] const char *RELOCO_STATIC_STR finish() noexcept {
    require(at_ == words_.size(), "too many operands");
    return message_;
  }

private:
  const module &m_;
  const function &f_;
  reloco::span<const std::uint32_t> words_;
  std::size_t at_ = 0;
  const char *RELOCO_STATIC_STR message_ = nullptr;
};

/** @brief The results of @p in have the types @p expected. */
[[nodiscard]] inline bool gives(const function &f, const instruction &in, reloco::span<const type> expected) noexcept {
  const reloco::span<const value_info> values = f.values();
  if (in.result_count != expected.size() || in.first_result > values.size() ||
      values.size() - in.first_result < expected.size()) {
    return false;
  }
  for (std::size_t i = 0; i < expected.size(); ++i) {
    if (values[in.first_result + i].of != expected[i]) {
      return false;
    }
  }
  return true;
}

[[nodiscard]] inline bool gives(const function &f, const instruction &in, type expected) noexcept {
  const reloco::array<type, 1> one{{expected}};
  return gives(f, in, one);
}

[[nodiscard]] inline bool gives_with_flag(const function &f, const instruction &in) noexcept {
  const reloco::array<type, 2> both{{in.of, type::i1}};
  return gives(f, in, both);
}

/** @brief The type of the first value operand, or `i1` if there is none; `operand_checker` reports that. */
[[nodiscard]] inline type first_type(const function &f, const instruction &in) noexcept {
  const reloco::span<const std::uint32_t> words = f.operands(in);
  return !words.empty() && words[0] < f.values().size() ? f.values()[words[0]].of : type::i1;
}

/** @brief A slow block that gives one @p t. */
inline void check_slow_of(operand_checker &check, type t) noexcept {
  const reloco::array<type, 1> result{{t}};
  check.slow(result);
}

inline void check_access(operand_checker &check, const module &m, const instruction &in, bool stores) noexcept {
  const std::uint32_t where = check.word();
  static_cast<void>(check.word()); // the offset: any will do
  check.require(where < m.regions().size(), "an access needs a region of this module");
  check.require(!stores || where >= m.regions().size() || m.regions()[where].kind != region_kind::read_only,
                "a store into a region that is read-only");
  check.require(in.of != type::i1, "i1 cannot be loaded or stored");
  check.require(!in.flags.contains(attribute::little | attribute::big), "an access has one byte order");
  if (stores) {
    check.value_of(in.of);
  }
  check.value_of(type::ptr);
  if (in.flags.contains(attribute::has_slow)) {
    check.value_of(type::i1);
    if (stores) {
      check.slow({});
    } else {
      check_slow_of(check, in.of);
    }
  }
}

inline void check_order(operand_checker &check, const module &m, const instruction &in) noexcept {
  const memory_order order = order_of(in);
  check.require(m.groups().contains(group::atomic), "atomics are not in the module's profile");
  check.require(order <= memory_order::seq_cst, "unknown order");
  check.require(in.op != opcode::atomic_load || !releases(order) || order == memory_order::seq_cst,
                "a load is relaxed, acquire or seq_cst");
  check.require(in.op != opcode::atomic_store || !acquires(order) || order == memory_order::seq_cst,
                "a store is relaxed, release or seq_cst");
  check.require(in.op != opcode::fence || order != memory_order::relaxed, "a relaxed fence does nothing");
}

inline void check_atomic(operand_checker &check, const module &m, const function &f, const instruction &in) noexcept {
  const type t = in.of;
  const bool only_loads = in.op == opcode::atomic_load;
  check_order(check, m, in);
  check.require(t != type::i64 || m.groups().contains(group::atomic_long),
                "atomics on i64 are not in the module's profile");
  check.require(t == type::ptr || (is_integer(t) && t != type::i1), "an atomic access is of an integer or pointer");
  check.require(!in.flags.intersects(attribute::aligned | attribute::little | attribute::big | attribute::volatile_),
                "an atomic access is aligned, in the machine's byte order, and has no attributes");
  if (in.op == opcode::atomic_rmw) {
    check.require(atomic_op_of(in) <= atomic_op::smax, "unknown operation");
    check.require(t != type::ptr || atomic_op_of(in) == atomic_op::xchg, "a pointer can only be exchanged");
  }
  const std::uint32_t where = check.word();
  static_cast<void>(check.word()); // the offset
  check.require(where < m.regions().size(), "an access needs a region of this module");
  check.require(only_loads || where >= m.regions().size() || m.regions()[where].kind != region_kind::read_only,
                "a store into a region that is read-only");
  for (std::uint32_t k = 2; k < pointer_operand(in.op); ++k) {
    check.value_of(t);
  }
  check.value_of(type::ptr);
  const reloco::array<type, 2> both{{t, type::i1}};
  const std::size_t count = in.op == opcode::atomic_store ? 0U : in.op == opcode::atomic_cmpxchg ? 2U : 1U;
  const reloco::span<const type> results = reloco::span<const type>(both).subspan(0, count);
  if (in.flags.contains(attribute::has_slow)) {
    check.value_of(type::i1);
    check.slow(results);
  }
  check.results(gives(f, in, results));
}

inline void check_conversion(operand_checker &check, const function &f, const instruction &in) noexcept {
  const type from = first_type(f, in);
  if (!is_integer(from) || !is_integer(in.of)) {
    check.require(false, "the conversion is between integers");
    return;
  }
  const bool narrows = in.op == opcode::trunc;
  check.require(narrows ? integer_bits(in.of) < integer_bits(from) : integer_bits(in.of) > integer_bits(from),
                narrows ? "trunc needs a narrower type" : "zext and sext need a wider type");
  check.value_of(from);
}

inline void check_call(operand_checker &check, const module &m, const function &f, const instruction &in) noexcept {
  const std::uint32_t index = check.word();
  if (index >= m.symbols().size()) {
    check.require(false, "a call needs a function of this module");
    return;
  }
  const symbol_info &callee = m.symbols()[index];
  check.values_of(m.parameters(callee.shape), is_indirect(in.op) ? 1U : 0U);
  if (is_indirect(in.op)) {
    check.value_of(type::ptr);
  }
  if (is_call(in.op)) {
    check.require(callee.kind != symbol_kind::host, "generated code cannot call a host function");
    check.require(gives(f, in, m.results(callee.shape)), "the call gives other results");
    return;
  }
  const symbol_info &self = m.symbols()[f.self().index];
  check.require(is_called_internally(callee.kind) && self.kind == symbol_kind::internal,
                "a tail call is between internal functions");
  check.require(same_types(m.results(callee.shape), m.results(self.shape)),
                "a tail call needs a function with the same results");
}

inline void check_stack_slot(operand_checker &check, const instruction &in) noexcept {
  const std::uint32_t size = check.word();
  const std::uint32_t alignment = check.word();
  check.require(in.parent == 0U, "a stack slot belongs in the entry block");
  check.require(size > 0U && size <= most_slot_size, "the size of a stack slot is from 1 to 1048576");
  check.require(alignment > 0U && alignment <= most_slot_alignment && (alignment & (alignment - 1U)) == 0U,
                "the alignment of a stack slot is 1, 2, 4, 8 or 16");
}

inline void check_switch(operand_checker &check, type t) noexcept {
  check.integers_only(t);
  check.value_of(t);
  check.branch();
  const std::uint64_t most = is_integer(t) ? reloco::low_bits<std::uint64_t>(integer_bits(t)) : 0U;
  std::uint64_t before = 0;
  for (bool first = true; check.ok() && !check.at_end(); first = false) {
    const std::uint64_t low = check.word();
    const std::uint64_t high = check.word();
    const std::uint64_t number = low | high << 32U;
    check.require(number <= most, "a case does not fit the type of the switch");
    check.require(first || number > before, "the cases of a switch must ascend, as unsigned numbers");
    check.branch();
    before = number;
  }
}

/** @brief The rules about which block may contain @p in. */
inline void check_place(operand_checker &check, const module &m, const function &f, const instruction &in) noexcept {
  if (in.parent >= f.blocks().size()) {
    check.require(false, "an instruction needs a block of this function");
    return;
  }
  const block_kind kind = f.blocks()[in.parent].kind;
  if (in.op == opcode::resume) {
    check.require(kind == block_kind::slow, "resume belongs in a slow block");
    check.values_of(m.results(f.blocks()[in.parent].shape));
  }
  if (kind != block_kind::normal) {
    check.require(in.op != opcode::br && in.op != opcode::br_if && in.op != opcode::switch_,
                  "an exit or slow block does not branch");
    check.require(in.op != opcode::detour && !in.flags.contains(attribute::has_slow),
                  "an exit or slow block cannot enter a slow block");
    check.require(kind != block_kind::exit || in.op != opcode::guard, "an exit block has no guards");
  }
}

} // namespace detail

MICROJIT_API const char *RELOCO_STATIC_STR check_instruction(const module &m, const function &f,
                                                             const instruction &in) noexcept {
  detail::operand_checker check(m, f, in);
  const type t = in.of;

  check.require(m.groups().contains(required_group(t)), "the type is not in the module's profile");
  check.require(is_access(in.op) || in.flags == attributes{}, "only accesses have attributes");
  detail::check_place(check, m, f, in);

  switch (in.op) {
  case opcode::integer:
    check.integers_only(t);
    check.require(in.sub <= static_cast<std::uint8_t>(int_op::smax), "unknown operation");
    check.value_of(t);
    check.value_of(t);
    check.results(detail::gives(f, in, t));
    break;
  case opcode::unary:
    check.integers_only(t);
    check.require(in.sub <= static_cast<std::uint8_t>(int_unary_op::bswap), "unknown operation");
    check.require(in.sub != static_cast<std::uint8_t>(int_unary_op::bswap) || (t != type::i1 && t != type::i8),
                  "bswap needs at least i16");
    check.value_of(t);
    check.results(detail::gives(f, in, t));
    break;
  case opcode::icmp:
    check.require(is_integer(t) || t == type::ptr, "icmp is for integers and pointers");
    check.require(in.sub <= static_cast<std::uint8_t>(int_cond::sge), "unknown condition");
    check.value_of(t);
    check.value_of(t);
    check.results(detail::gives(f, in, type::i1));
    break;
  case opcode::overflow:
    check.integers_only(t);
    check.require(in.sub <= static_cast<std::uint8_t>(overflow_op::umul), "unknown operation");
    check.value_of(t);
    check.value_of(t);
    check.results(detail::gives_with_flag(f, in));
    break;
  case opcode::add_carry:
  case opcode::sub_borrow:
    check.integers_only(t);
    check.value_of(t);
    check.value_of(t);
    check.value_of(type::i1);
    check.results(detail::gives_with_flag(f, in));
    break;
  case opcode::select:
    check.value_of(type::i1);
    check.value_of(t);
    check.value_of(t);
    check.results(detail::gives(f, in, t));
    break;
  case opcode::zext:
  case opcode::sext:
  case opcode::trunc:
    detail::check_conversion(check, f, in);
    check.results(detail::gives(f, in, t));
    break;
  case opcode::ptrtoint:
    check.integers_only(t);
    check.value_of(type::ptr);
    check.results(detail::gives(f, in, t));
    break;
  case opcode::inttoptr:
    check.integers_only(t); // `of` is the type of the operand
    check.value_of(t);
    check.results(detail::gives(f, in, type::ptr));
    break;
  case opcode::stack_slot:
    detail::check_stack_slot(check, in);
    check.results(detail::gives(f, in, type::ptr));
    break;
  case opcode::ptradd:
  case opcode::ptradd_s:
    check.integers_only(t); // `of` is the type of the index
    check.value_of(type::ptr);
    check.value_of(t);
    check.results(detail::gives(f, in, type::ptr));
    break;
  case opcode::load:
    detail::check_access(check, m, in, false);
    check.results(detail::gives(f, in, t));
    break;
  case opcode::store:
    detail::check_access(check, m, in, true);
    check.results(in.result_count == 0U);
    break;
  case opcode::detour:
    check.value_of(type::i1);
    check.value_of(t);
    detail::check_slow_of(check, t);
    check.results(detail::gives(f, in, t));
    break;
  case opcode::atomic_load:
  case opcode::atomic_store:
  case opcode::atomic_rmw:
  case opcode::atomic_cmpxchg:
    detail::check_atomic(check, m, f, in);
    break;
  case opcode::fence:
    detail::check_order(check, m, in);
    check.results(in.result_count == 0U);
    break;
  case opcode::call:
  case opcode::call_indirect:
    detail::check_call(check, m, f, in);
    break;
  case opcode::tail_call:
  case opcode::tail_call_indirect:
    detail::check_call(check, m, f, in);
    check.results(in.result_count == 0U);
    break;
  case opcode::guard:
    check.value_of(type::i1);
    check.leave();
    check.results(in.result_count == 0U);
    break;
  case opcode::source:
    static_cast<void>(check.word());
    check.results(in.result_count == 0U);
    break;
  case opcode::br:
    check.branch();
    check.results(in.result_count == 0U);
    break;
  case opcode::br_if:
    check.value_of(type::i1);
    check.branch();
    check.branch();
    check.results(in.result_count == 0U);
    break;
  case opcode::switch_:
    detail::check_switch(check, t);
    check.results(in.result_count == 0U);
    break;
  case opcode::ret:
    check.values_of(m.results(m.symbols()[f.self().index].shape));
    check.results(in.result_count == 0U);
    break;
  case opcode::resume: // its operands: see check_place
  case opcode::trap:
    check.results(in.result_count == 0U);
    break;
  }
  return check.finish();
}

namespace detail {

/** @brief Immediate dominators of the normal blocks (Cooper, Harvey and Kennedy). Others are only left through. */
class RELOCO_OWNER dominators {
public:
  static constexpr std::uint32_t none = handle<void>::none;

  explicit dominators(reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : layout_(alloc), number_(alloc), parent_(alloc), first_(alloc), size_(alloc), last_in_(alloc), edges_(alloc),
        stack_(alloc) {}

  [[nodiscard]] reloco::result<void> try_compute(const function &f) noexcept {
    const std::size_t count = f.blocks().size();
    RELOCO_RETURN_IF_ERROR(number_.try_resize(count, none));
    RELOCO_RETURN_IF_ERROR(parent_.try_resize(count, none));
    RELOCO_RETURN_IF_ERROR(last_in_.try_resize(count, none));
    for (std::uint32_t root = 0; root < count; ++root) {
      if (f.blocks()[root].kind == block_kind::normal && number_[root] == none) {
        RELOCO_RETURN_IF_ERROR(try_number(f, root));
      }
    }
    number_[0] = none - 2U; // the entry is above all others, also above the trees of dead blocks
    parent_[0] = 0;
    for (bool changed = true; changed;) {
      changed = false;
      for (std::size_t i = 1; i < layout_.size(); ++i) {
        const std::uint32_t b = layout_[i];
        std::uint32_t best = none;
        for (std::uint32_t e = last_in_[b]; e != none; e = edges_[e].next) {
          const std::uint32_t from = edges_[e].from;
          if (parent_[from] != none) {
            best = best == none ? from : common(best, from);
          }
        }
        if (parent_[b] != best) {
          parent_[b] = best;
          changed = true;
        }
      }
    }
    return try_number_tree(count);
  }

  /**
   * @brief The normal blocks in the order to print them: the entry first, and each after its dominators.
   *
   * Dead blocks, to which nothing leads from the entry, follow. They are treated as if the entry led to them.
   */
  [[nodiscard]] reloco::span<const std::uint32_t> layout() const noexcept RELOCO_LIFETIMEBOUND { return layout_; }

  /** @brief Every way to @p b leads through @p a. Both are normal blocks. */
  [[nodiscard]] bool dominates(std::uint32_t a, std::uint32_t b) const noexcept {
    return first_[b] >= first_[a] && first_[b] - first_[a] < size_[a];
  }

private:
  struct edge {
    std::uint32_t from = 0;
    std::uint32_t next = none; ///< Another edge to the same block.
  };
  struct frame {
    std::uint32_t at = 0;
    std::uint32_t next = 0; ///< The successor to look at next.
  };

  [[nodiscard]] std::uint32_t common(std::uint32_t a, std::uint32_t b) const noexcept {
    while (a != b) {
      while (number_[a] < number_[b]) {
        a = parent_[a];
      }
      while (number_[b] < number_[a]) {
        b = parent_[b];
      }
    }
    return a;
  }

  /** @brief The normal block that is successor @p which of @p b, or `none`. */
  [[nodiscard]] static std::uint32_t successor(const function &f, std::uint32_t b, std::uint32_t which) noexcept {
    std::uint32_t found = none;
    const instruction &last = f.instructions()[f.blocks()[b].last];
    visit_operands(
        f, last, [](value) {},
        [&](block to, std::uint32_t) {
          if (f.blocks()[to.index].kind == block_kind::normal && which-- == 0U) {
            found = to.index;
          }
        });
    return found;
  }

  [[nodiscard]] reloco::result<void> try_add_edge(std::uint32_t from, std::uint32_t to) noexcept {
    RELOCO_RETURN_IF_ERROR(edges_.try_push_back(edge{from, last_in_[to]}));
    last_in_[to] = static_cast<std::uint32_t>(edges_.size() - 1U);
    return {};
  }

  /** @brief Adds what @p root leads to and is not in the layout yet, in reverse postorder. */
  [[nodiscard]] reloco::result<void> try_number(const function &f, std::uint32_t root) noexcept {
    constexpr std::uint32_t seen = none - 1U;
    const std::size_t begin = layout_.size();
    if (root == 0U) {
      living_ = none;
    } else {
      living_ = living_ == none ? static_cast<std::uint32_t>(begin) : living_;
      RELOCO_RETURN_IF_ERROR(try_add_edge(0, root));
    }
    number_[root] = seen;
    RELOCO_RETURN_IF_ERROR(stack_.try_push_back(frame{root, 0}));
    while (!stack_.empty()) {
      const std::uint32_t from = stack_[stack_.size() - 1U].at;
      const std::uint32_t which = stack_[stack_.size() - 1U].next++;
      const std::uint32_t to = successor(f, from, which);
      if (to == none) {
        number_[from] = static_cast<std::uint32_t>(layout_.size());
        RELOCO_RETURN_IF_ERROR(layout_.try_push_back(from));
        RELOCO_RETURN_IF_ERROR(stack_.try_pop_back());
        continue;
      }
      if (root != 0U && number_[to] < living_) {
        continue; // a dead block does not change what holds in living ones
      }
      RELOCO_RETURN_IF_ERROR(try_add_edge(from, to));
      if (number_[to] == none) {
        number_[to] = seen;
        RELOCO_RETURN_IF_ERROR(stack_.try_push_back(frame{to, 0}));
      }
    }
    const std::size_t added = layout_.size() - begin;
    for (std::size_t k = 0; k < added / 2U; ++k) {
      const std::uint32_t kept = layout_[begin + k];
      layout_[begin + k] = layout_[layout_.size() - 1U - k];
      layout_[layout_.size() - 1U - k] = kept;
    }
    return {};
  }

  /** @brief Gives each block an interval that contains those of the blocks it dominates. */
  [[nodiscard]] reloco::result<void> try_number_tree(std::size_t count) noexcept {
    RELOCO_RETURN_IF_ERROR(first_.try_resize(count, 0U));
    RELOCO_RETURN_IF_ERROR(size_.try_resize(count, 1U));
    for (std::size_t i = layout_.size(); i-- > 1U;) {
      size_[parent_[layout_[i]]] += size_[layout_[i]];
    }
    // Where the next child of a block starts; `last_in_` is not needed any more.
    last_in_[0] = 1;
    for (std::size_t i = 1; i < layout_.size(); ++i) {
      const std::uint32_t b = layout_[i];
      const std::uint32_t above = parent_[b];
      first_[b] = last_in_[above];
      last_in_[above] += size_[b];
      last_in_[b] = first_[b] + 1U;
    }
    return {};
  }

  std::uint32_t living_ = none; ///< Blocks with a lower number can be reached.
  reloco::vector<std::uint32_t> layout_;
  reloco::vector<std::uint32_t> number_;
  reloco::vector<std::uint32_t> parent_;
  reloco::vector<std::uint32_t> first_;
  reloco::vector<std::uint32_t> size_;
  reloco::vector<std::uint32_t> last_in_;
  reloco::vector<edge> edges_;
  reloco::vector<frame> stack_;
};

/** @brief The value @p v may be used by the instruction @p user (its index) in block @p b. */
[[nodiscard]] inline const char *RELOCO_STATIC_STR check_use(const function &f, const dominators &tree, value v,
                                                             std::uint32_t user, std::uint32_t b) noexcept {
  const value_info &info = f.values()[v.index];
  if (info.kind == value_kind::constant) {
    return nullptr;
  }
  const bool result = info.kind == value_kind::result;
  const std::uint32_t home = result ? f.instructions()[info.definition].parent : info.definition;
  if (home == b) {
    // Instructions are only appended to a block, so a greater index is a later place.
    return !result || info.definition < user ? nullptr : "a value is used before it is defined";
  }
  if (!result && home == 0U) {
    return nullptr;
  }
  if (f.blocks()[b].kind != block_kind::normal) {
    return "an exit or slow block uses a value that was not passed to it";
  }
  if (f.blocks()[home].kind != block_kind::normal) {
    return "a value of an exit or slow block is used outside of it";
  }
  return tree.dominates(home, b) ? nullptr : "a value is used where it may not have been defined";
}

} // namespace detail

MICROJIT_API reloco::expected<void, problem> verify(const module &m, const function &f,
                                                    reloco::allocator_ref alloc) noexcept {
  constexpr std::uint32_t none = handle<void>::none;
  const auto blocks = f.blocks();
  const auto instructions = f.instructions();
  for (std::uint32_t b = 0; b < blocks.size(); ++b) {
    if (blocks[b].last == none || !is_terminator(instructions[blocks[b].last].op)) {
      return reloco::unexpected(problem{reloco::error::invalid_argument, "the block has no terminator", b, none});
    }
  }
  for (std::uint32_t i = 0; i < instructions.size(); ++i) {
    const instruction &in = instructions[i];
    const char *RELOCO_STATIC_STR message = check_instruction(m, f, in);
    if (message == nullptr && is_terminator(in.op) != (in.next == none)) {
      message = "only the last instruction of a block is a terminator";
    }
    if (message != nullptr) {
      return reloco::unexpected(problem{reloco::error::invalid_argument, message, in.parent, i});
    }
  }
  detail::dominators tree(alloc);
  if (auto computed = tree.try_compute(f); !computed) {
    return reloco::unexpected(problem{computed.error(), "out of memory", none, none});
  }
  for (std::uint32_t i = 0; i < instructions.size(); ++i) {
    const instruction &in = instructions[i];
    const char *RELOCO_STATIC_STR message = nullptr;
    visit_operands(
        f, in,
        [&](value v) {
          if (message == nullptr) {
            message = detail::check_use(f, tree, v, i, in.parent);
          }
        },
        [](block, std::uint32_t) {});
    if (message != nullptr) {
      return reloco::unexpected(problem{reloco::error::invalid_argument, message, in.parent, i});
    }
  }
  return {};
}
