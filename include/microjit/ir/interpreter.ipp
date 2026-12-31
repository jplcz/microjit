// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file interpreter.ipp
 * @brief Out-of-line bodies for `interpreter.hpp`, which includes this inside `namespace microjit::ir`.
 */

namespace detail {

/** @brief The integer type with the size of @p t. */
[[nodiscard]] constexpr type bits_of(type t) noexcept {
  switch (t) {
  case type::f32:
    return type::i32;
  case type::f64:
    return type::i64;
  case type::ptr:
    return sizeof(void *) == 8U ? type::i64 : type::i32;
  default:
    return t;
  }
}

/** @brief Loads the `T` at @p at; `volatile` accesses that are aligned are one access of that size. */
template <class T> [[nodiscard]] std::uint64_t load_at(std::uintptr_t at, bool is_volatile) noexcept {
  T value{};
  RELOCO_UNSAFE("the program names the address, and memory is its responsibility (design document, principle 3)") {
    if (is_volatile && at % alignof(T) == 0U) {
      value = *reinterpret_cast<const volatile T *>(at);
    } else {
      std::memcpy(&value, reinterpret_cast<const void *>(at), sizeof(T));
    }
  }
  return value;
}

template <class T> void store_at(std::uintptr_t at, std::uint64_t n, bool is_volatile) noexcept {
  const T value = static_cast<T>(n);
  RELOCO_UNSAFE("the program names the address, and memory is its responsibility (design document, principle 3)") {
    if (is_volatile && at % alignof(T) == 0U) {
      *reinterpret_cast<volatile T *>(at) = value;
    } else {
      std::memcpy(reinterpret_cast<void *>(at), &value, sizeof(T));
    }
  }
}

/** @brief `atomic_rmw` for a memory that contains @p old. */
[[nodiscard]] inline std::uint64_t eval_atomic(atomic_op op, type t, std::uint64_t old, std::uint64_t with) noexcept {
  switch (op) {
  case atomic_op::add:
    return eval(int_op::add, t, old, with);
  case atomic_op::and_:
    return old & with;
  case atomic_op::or_:
    return old | with;
  case atomic_op::xor_:
    return old ^ with;
  case atomic_op::umin:
    return eval(int_op::umin, t, old, with);
  case atomic_op::umax:
    return eval(int_op::umax, t, old, with);
  case atomic_op::smin:
    return eval(int_op::smin, t, old, with);
  case atomic_op::smax:
    return eval(int_op::smax, t, old, with);
  case atomic_op::xchg:
    break;
  }
  return with;
}

/** @brief Does the atomic access @p in to the `T` at @p at, with the operands @p a and @p b. Gives what was there, and
 * whether it was exchanged. The order is always the strongest one. */
template <class T>
[[nodiscard]] reloco::result<int_with_flag> try_atomic_at(const instruction &in, type t, std::uintptr_t at,
                                                          std::uint64_t a, std::uint64_t b) noexcept {
  if (at % sizeof(T) != 0U) {
    return reloco::unexpected(reloco::error::invalid_argument);
  }
  if constexpr ((sizeof(T) > 4U ? __GCC_ATOMIC_LLONG_LOCK_FREE : __GCC_ATOMIC_INT_LOCK_FREE) != 2) {
    return reloco::unexpected(reloco::error::unsupported_operation);
  } else {
    T old{};
    bool done = true;
    RELOCO_UNSAFE("the program names the address, and memory is its responsibility (design document, principle 3)") {
      using word [[gnu::aligned(sizeof(T))]] = T; // on some targets, those of 64 bits are often not; see above
      word *const memory = reinterpret_cast<word *>(at);
      if (in.op == opcode::atomic_store) {
        __atomic_store_n(memory, static_cast<T>(a), __ATOMIC_SEQ_CST);
      } else if (in.op == opcode::atomic_cmpxchg) {
        old = static_cast<T>(a);
        done = __atomic_compare_exchange_n(memory, &old, static_cast<T>(b), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
      } else {
        old = __atomic_load_n(memory, __ATOMIC_SEQ_CST);
        while (in.op == opcode::atomic_rmw &&
               !__atomic_compare_exchange_n(memory, &old, static_cast<T>(eval_atomic(atomic_op_of(in), t, old, a)),
                                            false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
        }
      }
    }
    return int_with_flag{old, done};
  }
}

/** @brief The memory has the other byte order than this machine. */
[[nodiscard]] constexpr bool is_swapped(attributes flags) noexcept {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
  return flags.contains(attribute::little);
#else
  return flags.contains(attribute::big);
#endif
}

[[nodiscard]] inline std::uint64_t load_memory(type t, std::uintptr_t at, attributes flags) noexcept {
  const bool once = flags.contains(attribute::volatile_);
  const type bits = bits_of(t);
  std::uint64_t n = 0;
  switch (bits) {
  case type::i8:
    return load_at<std::uint8_t>(at, once);
  case type::i16:
    n = load_at<std::uint16_t>(at, once);
    break;
  case type::i32:
    n = load_at<std::uint32_t>(at, once);
    break;
  default:
    n = load_at<std::uint64_t>(at, once);
    break;
  }
  return is_swapped(flags) ? eval(int_unary_op::bswap, bits, n) : n;
}

inline void store_memory(type t, std::uintptr_t at, std::uint64_t n, attributes flags) noexcept {
  const bool once = flags.contains(attribute::volatile_);
  const type bits = bits_of(t);
  if (bits != type::i8 && is_swapped(flags)) {
    n = eval(int_unary_op::bswap, bits, n);
  }
  switch (bits) {
  case type::i8:
    store_at<std::uint8_t>(at, n, once);
    return;
  case type::i16:
    store_at<std::uint16_t>(at, n, once);
    return;
  case type::i32:
    store_at<std::uint32_t>(at, n, once);
    return;
  default:
    store_at<std::uint64_t>(at, n, once);
    return;
  }
}

} // namespace detail

MICROJIT_API std::uint64_t interpreter::get(std::uint32_t v) const noexcept {
  const value_info info = running().values()[v];
  return info.kind == value_kind::constant ? running().constants()[info.definition] : values_[top().base + v];
}

/** @brief Starts the function @p body, whose arguments are in `moved_`, with the first instruction. */
MICROJIT_API reloco::result<void> interpreter::try_enter(std::uint32_t body) noexcept {
  frame f(frames_.get_allocator());
  f.body = body;
  f.at = m_.functions()[body].blocks()[0].first;
  f.base = values_.size();
  const std::size_t size = RELOCO_TRY(reloco::checked_add(f.base, m_.functions()[body].values().size()));
  RELOCO_RETURN_IF_ERROR(values_.try_resize(size, 0U));
  RELOCO_RETURN_IF_ERROR(frames_.try_push_back(std::move(f)));
  spread(m_.functions()[body].blocks()[0].first_parameter);
  return {};
}

/** @brief Reads @p count values into `moved_`: the operands of @p in from the word @p first on. */
MICROJIT_API reloco::result<void> interpreter::try_collect(const instruction &in, std::size_t first,
                                                           std::size_t count) noexcept {
  moved_.clear();
  for (std::size_t i = 0; i < count; ++i) {
    const std::uint64_t n = get(word(in, first + i));
    RELOCO_RETURN_IF_ERROR(moved_.try_push_back(n));
  }
  return {};
}

/** @brief Sets the values from @p first on to `moved_`. */
MICROJIT_API void interpreter::spread(std::uint32_t first) noexcept {
  const std::size_t to = top().base + first;
  for (std::size_t i = 0; i < moved_.size(); ++i) {
    values_[to + i] = moved_[i];
  }
}

/** @brief Continues at the target whose block is the word @p at of @p in. Its arguments follow. */
MICROJIT_API reloco::result<void> interpreter::try_go_to(const instruction &in, std::size_t at) noexcept {
  RELOCO_RETURN_IF_ERROR(try_collect(in, at + 2U, word(in, at + 1U)));
  const block_info b = running().blocks()[word(in, at)];
  spread(b.first_parameter);
  top().at = b.first;
  return {};
}

MICROJIT_API reloco::result<void> interpreter::try_access(const instruction &in) noexcept {
  const bool stores = in.op == opcode::store;
  const std::size_t pointer = pointer_operand(in.op);
  if (in.flags.contains(attribute::has_slow) && get(word(in, pointer + 1U)) == 0U) {
    top().detour = top().at;
    return try_go_to(in, pointer + 2U);
  }
  const std::uint64_t offset = eval_sext(type::i32, type::i64, word(in, 1));
  const auto at = static_cast<std::uintptr_t>(get(word(in, pointer)) + offset);
  if (is_atomic(in.op)) {
    return try_atomic(in, at);
  }
  if (stores) {
    detail::store_memory(in.of, at, get(word(in, 2)), in.flags);
  } else {
    set(in.first_result, detail::load_memory(in.of, at, in.flags));
  }
  top().at = in.next;
  return {};
}

MICROJIT_API reloco::result<void> interpreter::try_atomic(const instruction &in, std::uintptr_t at) noexcept {
  const type t = detail::bits_of(in.of);
  const std::uint64_t a = in.op == opcode::atomic_load ? 0U : get(word(in, 2));
  const std::uint64_t b = in.op == opcode::atomic_cmpxchg ? get(word(in, 3)) : 0U;
  const int_with_flag done = RELOCO_TRY(t == type::i8    ? detail::try_atomic_at<std::uint8_t>(in, t, at, a, b)
                                        : t == type::i16 ? detail::try_atomic_at<std::uint16_t>(in, t, at, a, b)
                                        : t == type::i32 ? detail::try_atomic_at<std::uint32_t>(in, t, at, a, b)
                                                         : detail::try_atomic_at<std::uint64_t>(in, t, at, a, b));
  if (in.result_count > 0U) {
    set(in.first_result, done.value);
  }
  if (in.result_count > 1U) {
    set(in.first_result + 1U, done.flag ? 1U : 0U);
  }
  top().at = in.next;
  return {};
}

/** @brief The function at @p address, if generated code can call it as it calls @p like. */
MICROJIT_API reloco::optional<symbol> interpreter::function_at(std::uint64_t address, symbol like) const noexcept {
  const symbol_info wanted = m_.symbols()[like.index];
  for (std::uint32_t i = 0; address != 0U && i < addresses_.size() && i < m_.symbols().size(); ++i) {
    const symbol_info found = m_.symbols()[i];
    const bool same_way =
        found.kind != symbol_kind::link && is_called_internally(found.kind) == is_called_internally(wanted.kind);
    if (addresses_[i] == address && same_way &&
        detail::same_types(m_.parameters(found.shape), m_.parameters(wanted.shape)) &&
        detail::same_types(m_.results(found.shape), m_.results(wanted.shape))) {
      return symbol{i};
    }
  }
  return reloco::nullopt;
}

MICROJIT_API reloco::result<void> interpreter::try_call_from(const instruction &in) noexcept {
  symbol callee{word(in, 0)};
  if (is_indirect(in.op)) {
    const reloco::optional<symbol> found = function_at(get(word(in, in.operand_count - std::size_t{1})), callee);
    if (!found) {
      return reloco::unexpected(reloco::error::invalid_argument);
    }
    callee = found.value();
  }
  if (m_.symbols()[callee.index].kind == symbol_kind::link) {
    const std::uint64_t to = callee.index < addresses_.size() ? addresses_[callee.index] : 0U;
    const reloco::optional<symbol> found =
        to != 0U ? function_at(to, callee) : reloco::optional<symbol>(symbol{m_.symbols()[callee.index].body});
    if (!found) {
      return reloco::unexpected(reloco::error::invalid_argument);
    }
    callee = found.value();
  }
  const symbol_info info = m_.symbols()[callee.index];
  RELOCO_RETURN_IF_ERROR(try_collect(in, 1, argument_count(in)));
  if (info.kind != symbol_kind::external) {
    if (is_tail_call(in.op)) {
      const std::size_t base = top().base;
      RELOCO_RETURN_IF_ERROR(frames_.try_pop_back());
      RELOCO_RETURN_IF_ERROR(values_.try_resize(base, 0U));
    }
    return try_enter(info.body); // a caller stays at its call until `ret`
  }
  given_.clear();
  RELOCO_RETURN_IF_ERROR(given_.try_resize(info.shape.result_count, 0U));
  externals_(callee, moved_, given_);
  for (std::uint32_t i = 0; i < info.shape.result_count; ++i) {
    const std::uint32_t v = in.first_result + i;
    const type bits = detail::bits_of(running().values()[v].of);
    set(v, eval_zext(bits, bits, given_[i])); // whatever a host leaves above the type does not count
  }
  top().at = in.next;
  return {};
}

/** @brief What gives a result from its operands alone. */
MICROJIT_API void interpreter::compute(const instruction &in) noexcept {
  const reloco::span<const std::uint32_t> words = running().operands(in);
  const std::uint64_t a = get(words[0]);
  const std::uint64_t b = words.size() > 1U ? get(words[1]) : 0U;
  const std::uint64_t c = words.size() > 2U ? get(words[2]) : 0U;
  const type first = detail::bits_of(running().values()[words[0]].of);
  std::uint64_t r = 0;
  switch (in.op) {
  case opcode::integer:
    r = eval(static_cast<int_op>(in.sub), in.of, a, b);
    break;
  case opcode::unary:
    r = eval(static_cast<int_unary_op>(in.sub), in.of, a);
    break;
  case opcode::icmp:
    r = eval(static_cast<int_cond>(in.sub), first, a, b) ? 1U : 0U;
    break;
  case opcode::select:
    r = a != 0U ? b : c;
    break;
  case opcode::zext:
  case opcode::trunc:
  case opcode::ptrtoint:
    r = eval_zext(first, in.of, a);
    break;
  case opcode::sext:
    r = eval_sext(first, in.of, a);
    break;
  case opcode::inttoptr:
    r = eval_zext(first, detail::bits_of(type::ptr), a);
    break;
  case opcode::ptradd:
    r = eval(int_op::add, first, a, b);
    break;
  case opcode::ptradd_s:
    r = eval(int_op::add, first, a, eval_sext(in.of, type::i64, b));
    break;
  case opcode::overflow:
  case opcode::add_carry:
  case opcode::sub_borrow: {
    const int_with_flag both = in.op == opcode::overflow    ? eval(static_cast<overflow_op>(in.sub), in.of, a, b)
                               : in.op == opcode::add_carry ? eval_add_carry(in.of, a, b, c != 0U)
                                                            : eval_sub_borrow(in.of, a, b, c != 0U);
    set(in.first_result + 1U, both.flag ? 1U : 0U);
    r = both.value;
    break;
  }
  default:
    RELOCO_ASSERT(false, "interpreter: an operation without an implementation");
    break;
  }
  set(in.first_result, r);
  top().at = in.next;
}

/** @brief The first `stack_slot` of a call makes the memory for all, since that must not move afterwards. */
MICROJIT_API reloco::result<void> interpreter::try_add_slot(const instruction &in) noexcept {
  const auto end_of = [](std::size_t used, std::uint32_t size, std::uint32_t alignment) noexcept {
    const std::size_t start = used + (alignment - used % alignment) % alignment;
    return reloco::checked_add(start, std::size_t{size});
  };
  if (top().slots.empty()) {
    std::size_t all = 0;
    for (std::uint32_t i = top().at; i != handle<void>::none; i = running().instructions()[i].next) {
      const instruction each = running().instructions()[i];
      if (each.op == opcode::stack_slot) {
        all = RELOCO_TRY(end_of(all, word(each, 0), word(each, 1)));
      }
    }
    slot_bytes garbage;
    garbage.bytes.fill(0xA5);
    RELOCO_RETURN_IF_ERROR(top().slots.try_resize(all / most_slot_alignment + 1U, garbage));
  }
  const std::uint32_t size = word(in, 0);
  const std::size_t end = RELOCO_TRY(end_of(top().used, size, word(in, 1)));
  std::uint64_t start = 0;
  RELOCO_UNSAFE("only the number is used, and the frame keeps the memory") {
    start = reinterpret_cast<std::uintptr_t>(top().slots.data());
  }
  set(in.first_result, start + end - size);
  top().used = end;
  top().at = in.next;
  return {};
}

/** @brief Runs @p in, unless it is `ret` or `trap`. */
MICROJIT_API reloco::result<void> interpreter::try_step(const instruction &in) noexcept {
  switch (in.op) {
  case opcode::load:
  case opcode::store:
  case opcode::atomic_load:
  case opcode::atomic_store:
  case opcode::atomic_rmw:
  case opcode::atomic_cmpxchg:
    return try_access(in);
  case opcode::fence:
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    top().at = in.next;
    return {};
  case opcode::call:
  case opcode::call_indirect:
  case opcode::tail_call:
  case opcode::tail_call_indirect:
    return try_call_from(in);
  case opcode::stack_slot:
    return try_add_slot(in);
  case opcode::source:
    top().at = in.next;
    return {};
  case opcode::guard:
    if (get(word(in, 0)) == 0U) {
      return try_go_to(in, 1);
    }
    top().at = in.next;
    return {};
  case opcode::detour:
    if (get(word(in, 0)) == 0U) {
      top().detour = top().at;
      return try_go_to(in, 2);
    }
    set(in.first_result, get(word(in, 1)));
    top().at = in.next;
    return {};
  case opcode::br:
    return try_go_to(in, 0);
  case opcode::br_if: {
    const std::size_t second = std::size_t{word(in, 2)} + 3U;
    return get(word(in, 0)) != 0U ? try_go_to(in, 1) : try_go_to(in, second);
  }
  case opcode::switch_: {
    const std::uint64_t wanted = get(word(in, 0));
    const reloco::span<const std::uint32_t> words = running().operands(in);
    std::size_t to = 1;
    for (std::size_t at = next_case(words, 1); at < words.size(); at = next_case(words, at)) {
      if (case_number(words, at) == wanted) {
        to = at;
        break;
      }
    }
    return try_go_to(in, to);
  }
  case opcode::resume: {
    RELOCO_RETURN_IF_ERROR(try_collect(in, 0, in.operand_count));
    const instruction waiting = running().instructions()[top().detour];
    spread(waiting.first_result);
    top().at = waiting.next;
    return {};
  }
  default:
    compute(in);
    return {};
  }
}

MICROJIT_API reloco::result<outcome> interpreter::try_call(symbol callee, reloco::span<const std::uint64_t> arguments,
                                                           reloco::span<std::uint64_t> results,
                                                           std::uint64_t steps) noexcept {
  if (callee.index >= m_.symbols().size() || !has_body(m_.symbols()[callee.index].kind)) {
    return reloco::unexpected(reloco::error::invalid_argument);
  }
  const symbol_info info = m_.symbols()[callee.index];
  if (arguments.size() != info.shape.parameter_count || results.size() != info.shape.result_count) {
    return reloco::unexpected(reloco::error::invalid_argument);
  }
  frames_.clear();
  values_.clear();
  moved_.clear();
  for (std::size_t i = 0; i < arguments.size(); ++i) {
    const type bits = detail::bits_of(m_.parameters(info.shape)[i]);
    RELOCO_RETURN_IF_ERROR(moved_.try_push_back(eval_zext(bits, bits, arguments[i])));
  }
  RELOCO_RETURN_IF_ERROR(try_enter(info.body));
  for (; steps > 0U; --steps) {
    const instruction in = running().instructions()[top().at];
    if (in.op == opcode::trap) {
      return outcome::trapped;
    }
    if (in.op != opcode::ret) {
      RELOCO_RETURN_IF_ERROR(try_step(in));
      continue;
    }
    RELOCO_RETURN_IF_ERROR(try_collect(in, 0, in.operand_count));
    const std::size_t base = top().base;
    RELOCO_RETURN_IF_ERROR(frames_.try_pop_back());
    RELOCO_RETURN_IF_ERROR(values_.try_resize(base, 0U));
    if (frames_.empty()) {
      for (std::size_t i = 0; i < results.size(); ++i) {
        results[i] = moved_[i];
      }
      return outcome::returned;
    }
    const instruction call = running().instructions()[top().at];
    spread(call.first_result);
    top().at = call.next;
  }
  return outcome::out_of_steps;
}
