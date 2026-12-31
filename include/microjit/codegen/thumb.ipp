// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file thumb.ipp
 * @brief Out-of-line bodies for `thumb.hpp`, which includes this inside `namespace microjit::codegen`.
 */

namespace detail::t32 {

using arch::thumb::access;
using arch::thumb::alu_op;
using arch::thumb::bit_op;
using arch::thumb::cond;
using arch::thumb::encoder;
using arch::thumb::flags;
using arch::thumb::immediate;
using arch::thumb::label;
using arch::thumb::long_op;
using arch::thumb::reg;
using arch::thumb::reg_list;
using arch::thumb::shift_op;
using arch::thumb::shifted;
using ir::opcode;
using ir::type;

inline constexpr std::uint32_t none = ir::handle<void>::none;

// These are never the home of a value: every instruction may use them. Moves only use the first two.
inline constexpr reg work = reg::r12;
inline constexpr reg work_2 = reg::lr;
inline constexpr reg work_3 = reg::r3;

inline constexpr reloco::array<std::uint8_t, 4> argument_numbers{{0, 1, 2, 3}};
inline constexpr register_file homes{0x007U, 0xFF0U, argument_numbers}; ///< r0 to r2, and r4 to r11.
inline constexpr std::uint32_t passed_in_registers = 4;

[[nodiscard]] constexpr selection_rules what_instructions_do() noexcept {
  selection_rules rules;
  rules.free_zext = true;
  rules.indexed_access = true;
  rules.most_shift = 3;
  rules.most_sum_shift = 31;
  rules.compare_and_use = true;
  rules.keep_in_flags = true;
  rules.pointer_bits = 32;
  return rules;
}

/** @brief How many bits of a value count. The others are 0. */
[[nodiscard]] constexpr unsigned bits_of(type t) noexcept { return ir::is_integer(t) ? ir::integer_bits(t) : 32U; }

[[nodiscard]] constexpr access access_of(type t) noexcept {
  switch (t) {
  case type::i1:
  case type::i8:
    return access::u8;
  case type::i16:
    return access::u16;
  default:
    return access::w32;
  }
}

/** @brief Where the bits of a value are: a register, a word at sp + `offset`, or a constant. */
struct place {
  enum class kind : std::uint8_t { reg, stack, constant };
  kind where = kind::constant;
  reg in = reg::r0;
  std::int32_t offset = 0;
  std::uint32_t bits = 0;

  [[nodiscard]] bool is(reg r) const noexcept { return where == kind::reg && in == r; }
  [[nodiscard]] bool is_constant() const noexcept { return where == kind::constant; }
  [[nodiscard]] bool same(const place &o) const noexcept {
    return where == o.where && where != kind::constant && (where == kind::reg ? in == o.in : offset == o.offset);
  }
};

[[nodiscard]] constexpr place in_register(reg r) noexcept { return place{place::kind::reg, r, 0, 0}; }
[[nodiscard]] constexpr place on_stack(std::int32_t offset) noexcept {
  return place{place::kind::stack, reg::r0, offset, 0};
}
[[nodiscard]] constexpr place number(std::uint32_t n) noexcept { return place{place::kind::constant, reg::r0, 0, n}; }

struct move {
  place to{};
  place from{};
};

/** @brief Code to generate later, away from the path that is usually taken. */
struct stub {
  enum class kind : std::uint8_t {
    leave,  ///< Passes the arguments of a target, and jumps there.
    detour, ///< The same for a slow block, which is to come back.
  };
  kind what = kind::leave;
  label from{};
  std::uint32_t instruction = 0;
  std::uint32_t target = 0; ///< Which operand the target starts with.
  std::uint32_t site = 0;   ///< For `detour`.
};

/** @brief A place that a slow block comes back to. */
struct site {
  label back{};
  std::uint32_t instruction = 0;
  std::uint32_t next = none; ///< Another one of the same block.
};

/** @brief The address of an external, in the code after the instruction that loads it. */
struct literal {
  label at{};
  ir::symbol to{};
};

/**
 * @brief The words in which a function takes its arguments, or has its results: the first four are r0 to r3, and the
 * rest is on the stack.
 *
 * It goes through the types that the function had before `i64` became pairs.
 */
class word_counter {
public:
  /** @brief The word for a value of type @p t: the first of two for an `i64`. */
  [[nodiscard]] std::uint32_t next(type t) noexcept {
    const bool is_long = t == type::i64;
    if (is_long) {
      words_ += words_ % 2U;
    }
    const std::uint32_t at = words_;
    words_ += is_long ? 2U : 1U;
    return at;
  }
  void skip() noexcept { ++words_; }
  [[nodiscard]] std::uint32_t words() const noexcept { return words_; }

private:
  std::uint32_t words_ = 0;
};

/** @brief Generates the code of one function. */
class RELOCO_OWNER function_generator {
public:
  /** @p before is the module with `i64`, and @p m what it has become. */
  function_generator(encoder &e RELOCO_LIFETIMEBOUND, const ir::module &before RELOCO_LIFETIMEBOUND,
                     const ir::module &m RELOCO_LIFETIMEBOUND, const ir::function &f RELOCO_LIFETIMEBOUND,
                     reloco::span<const label> functions RELOCO_LIFETIMEBOUND, const thumb_options &options,
                     machine_code &out RELOCO_LIFETIMEBOUND, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : e_(e), before_(before), m_(m), f_(f), functions_(functions), options_(options), out_(out), chosen_(alloc),
        homes_(alloc), blocks_(alloc), moves_(alloc), stubs_(alloc), sites_(alloc), first_site_(alloc),
        literals_(alloc), words_(alloc) {}

  [[nodiscard]] reloco::expected<void, ir::problem> try_generate() noexcept {
    const auto selected = chosen_.try_compute(f_, what_instructions_do());
    check(selected);
    if (!failed_) {
      const auto computed = homes_.try_compute(f_, chosen_, homes);
      check(computed);
    }
    if (!failed_) {
      lay_out_frame();
    }
    if (!failed_) {
      position(source_position::unknown);
      prologue();
      all_blocks();
      put_literals();
    }
    if (failed_) {
      return reloco::unexpected(problem_);
    }
    return {};
  }

private:
  // --- Errors ---

  void fail(reloco::error code, const char *RELOCO_STATIC_STR message) noexcept {
    if (!failed_) {
      failed_ = true;
      problem_ = ir::problem{code, message, block_, at_};
    }
  }
  void refuse(const char *RELOCO_STATIC_STR message) noexcept { fail(reloco::error::unsupported_operation, message); }
  void check(const reloco::result<void> &r) noexcept {
    if (!r) {
      fail(r.error(), "out of memory");
    }
  }

  // --- Calling conventions ---

  [[nodiscard]] bool is_internal(ir::symbol s) const noexcept {
    return m_.symbols()[s.index].kind == ir::symbol_kind::internal;
  }
  /** @brief The results are in a struct, whose address is the first argument. */
  [[nodiscard]] bool returns_struct(ir::symbol s) const noexcept {
    return !is_internal(s) && before_.symbols()[s.index].shape.result_count > 1U;
  }

  /** @brief Fills `words_` with the word for each argument of @p s, and returns how many words there are. */
  [[nodiscard]] std::uint32_t place_arguments(ir::symbol s) noexcept {
    words_.clear();
    word_counter count;
    if (is_internal(s)) {
      for (std::uint32_t i = 0; i < m_.symbols()[s.index].shape.parameter_count; ++i) {
        const std::uint32_t at = count.next(type::i32);
        const auto added = words_.try_push_back(at);
        check(added);
      }
      return count.words();
    }
    if (returns_struct(s)) {
      count.skip();
    }
    place_words(before_.parameters(before_.symbols()[s.index].shape), count);
    return count.words();
  }
  /** @brief The same for the results: in registers, or in the struct. */
  [[nodiscard]] std::uint32_t place_results(ir::symbol s) noexcept {
    words_.clear();
    word_counter count;
    if (is_internal(s)) {
      for (std::uint32_t i = 0; i < m_.symbols()[s.index].shape.result_count; ++i) {
        const std::uint32_t at = count.next(type::i32);
        const auto added = words_.try_push_back(at);
        check(added);
      }
      return count.words();
    }
    place_words(before_.results(before_.symbols()[s.index].shape), count);
    return count.words();
  }
  void place_words(reloco::span<const type> types, word_counter &count) noexcept {
    for (const type t : types) {
      const std::uint32_t at = count.next(t);
      const auto added = words_.try_push_back(at);
      check(added);
      if (t == type::i64) {
        const auto more = words_.try_push_back(at + 1U);
        check(more);
      }
    }
  }
  [[nodiscard]] static constexpr std::uint32_t words_on_stack(std::uint32_t count) noexcept {
    return count > passed_in_registers ? count - passed_in_registers : 0U;
  }

  // --- The stack: from sp up, arguments for calls and structs of results, passed values, saved registers, a word for
  // the number of a site, the address for the results, slots, and the registers that were pushed ---

  [[nodiscard]] static constexpr std::int32_t bytes(std::size_t words) noexcept {
    return static_cast<std::int32_t>(words * 4U);
  }
  /** @brief Values on their way to and from slow blocks. */
  [[nodiscard]] place passed(std::size_t i) const noexcept { return on_stack(bytes(passed_at_ + i)); }
  [[nodiscard]] place saved(std::size_t i) const noexcept { return on_stack(bytes(saved_at_ + i)); }
  [[nodiscard]] place slot(std::size_t i) const noexcept { return on_stack(bytes(slots_at_ + i)); }
  [[nodiscard]] place result_address() const noexcept { return on_stack(bytes(result_address_at_)); }
  [[nodiscard]] std::int32_t site_number() const noexcept { return saved(12).offset; }
  /** @brief The arguments that this function was given on the stack. */
  [[nodiscard]] place incoming(std::size_t i) const noexcept { return on_stack(frame_ + bytes(pushed_ + i)); }
  /** @brief The word @p i of the arguments that this function was given. */
  [[nodiscard]] place given(std::uint32_t i) const noexcept {
    return i < passed_in_registers ? in_register(static_cast<reg>(i)) : incoming(i - passed_in_registers);
  }

  /** @brief Values that are moved in two steps, through the frame. */
  [[nodiscard]] static constexpr std::size_t if_many(std::size_t count) noexcept {
    return count > most_direct ? count : 0U;
  }
  [[nodiscard]] static constexpr std::size_t largest(std::size_t a, std::size_t b) noexcept { return a < b ? b : a; }

  void lay_out_frame() noexcept {
    std::size_t outgoing = 0;
    std::size_t passing = 0;
    bool has_slow = false;
    for (const ir::block_info &b : f_.blocks()) {
      const bool slow = b.kind == ir::block_kind::slow;
      has_slow = has_slow || slow;
      passing = largest(passing, slow ? largest(b.shape.parameter_count, b.shape.result_count)
                                      : if_many(b.shape.parameter_count));
    }
    for (const ir::instruction &in : f_.instructions()) {
      if (in.op != opcode::call && in.op != opcode::tail_call) {
        continue;
      }
      passing = largest(passing, if_many(in.operand_count));
      if (in.op == opcode::tail_call) {
        continue; // its arguments go where those of this function are
      }
      const ir::symbol callee{word(in, 0)};
      const std::uint32_t arguments = words_on_stack(place_arguments(callee));
      const std::uint32_t results = returns_struct(callee) ? place_results(callee) : 0U;
      outgoing = largest(outgoing, std::size_t{arguments} + arguments % 2U + results);
    }
    outgoing += outgoing % 2U;
    passed_at_ = outgoing;
    saved_at_ = passed_at_ + passing;
    result_address_at_ = saved_at_ + (has_slow ? 13U : 0U); // 12 registers and the number of a site
    slots_at_ = result_address_at_ + (returns_struct(f_.self()) ? 1U : 0U);
    std::size_t size = slots_at_ + homes_.slots();
    kept_ = reg_list{static_cast<std::uint16_t>(homes_.used() & homes.kept)};
    pushed_ = 1; // lr, which is a register to work with
    for (std::uint32_t left = kept_.bits; left != 0U; left &= left - 1U) {
      ++pushed_;
    }
    size += (size + pushed_) % 2U; // always a multiple of 8 bytes
    if (size > options_.most_frame / 4U || size > 768U) {
      refuse("the function needs more stack than allowed");
      return;
    }
    frame_ = bytes(size);
    const std::uint32_t own = words_on_stack(place_arguments(f_.self()));
    if (!arch::thumb::reaches(incoming(own).offset)) {
      refuse("the function has too many parameters");
    }
  }

  void prologue() noexcept {
    e_.push(kept_.with(reg::lr));
    if (frame_ != 0) {
      e_.alu(alu_op::sub, flags::any, reg::sp, reg::sp, static_cast<std::uint32_t>(frame_));
    }
    if (returns_struct(f_.self())) {
      copy(result_address(), in_register(reg::r0));
    }
    const ir::block_info entry = f_.blocks()[0];
    static_cast<void>(place_arguments(f_.self()));
    for (std::uint32_t i = 0; i < entry.shape.parameter_count && !failed_; ++i) {
      const std::uint32_t v = entry.first_parameter + i;
      const place from = given(words_[i]);
      if (!is_internal(f_.self())) {
        clear_above(f_.values()[v].of, from);
      }
      add_move(home(v), from);
    }
    do_moves();
  }

  /** @brief C++ may leave something else above a value of fewer than 32 bits. Changes the first register to work with.
   */
  void clear_above(type t, const place &p) noexcept {
    if (bits_of(t) == 32U) {
      return;
    }
    if (p.where == place::kind::reg) {
      extend(t, p.in, p.in);
      return;
    }
    // The words belong to the function that is called.
    e_.load(access_of(t), work, reg::sp, p.offset);
    e_.store(access::w32, work, reg::sp, p.offset);
  }

  void epilogue(reg last) noexcept {
    if (frame_ != 0) {
      e_.alu(alu_op::add, flags::any, reg::sp, reg::sp, static_cast<std::uint32_t>(frame_));
    }
    e_.pop(kept_.with(last));
  }

  // --- Values ---

  /** @brief Where @p v is. If it is absorbed, it must be a `zext`, which is where its operand is. */
  [[nodiscard]] place home(std::uint32_t v) const noexcept {
    for (auto inner = chosen_.absorbed(f_, v); inner; inner = chosen_.absorbed(f_, v)) {
      v = word(inner.value(), 0);
    }
    const ir::value_info info = f_.values()[v];
    if (info.kind == ir::value_kind::constant) {
      return number(static_cast<std::uint32_t>(f_.constants()[info.definition]));
    }
    const location l = homes_.home(ir::value{v});
    return l.where == location::kind::reg ? in_register(static_cast<reg>(l.index)) : slot(l.index);
  }
  [[nodiscard]] std::uint32_t word(const ir::instruction &in, std::size_t i) const noexcept {
    return f_.operands(in)[i];
  }
  [[nodiscard]] place operand(const ir::instruction &in, std::size_t i) const noexcept { return home(word(in, i)); }
  [[nodiscard]] place result(const ir::instruction &in, std::uint32_t i = 0) const noexcept {
    return home(in.first_result + i);
  }

  void copy(reg to, const place &from, flags f = flags::any) noexcept {
    if (from.where == place::kind::constant) {
      e_.move_immediate(to, from.bits, f);
    } else if (from.where == place::kind::stack) {
      e_.load(access::w32, to, reg::sp, from.offset);
    } else if (from.in != to) {
      e_.move(to, from.in);
    }
  }
  /** @brief May change `work` if @p from is not a register. */
  void copy(const place &to, const place &from, flags f = flags::any) noexcept {
    if (to.where == place::kind::reg) {
      copy(to.in, from, f);
      return;
    }
    const reg r = in_some_register(from, work, f);
    e_.store(access::w32, r, reg::sp, to.offset);
  }
  /** @brief A register that holds the value: its home, or else @p other, into which it is loaded. */
  [[nodiscard]] reg in_some_register(const place &p, reg other, flags f = flags::any) noexcept {
    if (p.where == place::kind::reg) {
      return p.in;
    }
    copy(other, p, f);
    return other;
  }
  /** @brief A register to compute @p to in, which may be that of an operand: for the last instruction. */
  [[nodiscard]] static reg last_register(const place &to) noexcept {
    return to.where == place::kind::reg ? to.in : work;
  }

  /** @brief The lowest bits of @p from, as a type of less than 32 bits is held. */
  void extend(type t, reg to, reg from) noexcept {
    switch (t) {
    case type::i1:
      e_.extract(false, to, from, 0, 1);
      return;
    case type::i8:
      e_.extend(access::u8, to, from);
      return;
    case type::i16:
      e_.extend(access::u16, to, from);
      return;
    default:
      if (to != from) {
        e_.move(to, from);
      }
      return;
    }
  }
  /** @brief The same, with the sign in all bits above. */
  void extend_sign(type t, reg to, reg from) noexcept {
    if (t == type::i8 || t == type::i16) {
      e_.extend(t == type::i8 ? access::s8 : access::s16, to, from);
    } else if (t == type::i1) {
      e_.extract(true, to, from, 0, 1);
    } else if (to != from) {
      e_.move(to, from);
    }
  }
  /** @brief The operand as a signed number, in some register. */
  [[nodiscard]] reg with_sign(type t, const place &p, reg other) noexcept {
    if (p.is_constant()) {
      const auto n = static_cast<std::uint32_t>(ir::eval_sext(t, type::i32, p.bits));
      e_.move_immediate(other, n, flags::any);
      return other;
    }
    const reg r = in_some_register(p, other);
    if (bits_of(t) == 32U) {
      return r;
    }
    extend_sign(t, other, r);
    return other;
  }

  // --- Moves that happen at once ---

  static constexpr std::size_t most_direct = 32; ///< More are moved in two steps, as that takes linear time.

  void add_move(const place &to, const place &from) noexcept {
    if (!to.same(from)) {
      const auto added = moves_.try_push_back(move{to, from});
      check(added);
    }
  }
  [[nodiscard]] bool is_needed(std::size_t except, const place &p) const noexcept {
    for (std::size_t i = 0; i < moves_.size(); ++i) {
      if (i != except && moves_[i].from.same(p)) {
        return true;
      }
    }
    return false;
  }

  /** @brief All of `moves_`, as if every source was read before the first destination is written. */
  void do_moves() noexcept {
    if (moves_.size() > most_direct) {
      for (std::size_t i = 0; i < moves_.size(); ++i) {
        if (!moves_[i].from.is_constant()) {
          const place from = moves_[i].from;
          jump_over_literals();
          copy(passed(i), from);
          moves_[i].from = passed(i);
        }
      }
      for (std::size_t i = 0; i < moves_.size(); ++i) {
        const move one = moves_[i];
        jump_over_literals();
        copy(one.to, one.from);
      }
      moves_.clear();
      return;
    }
    while (!moves_.empty() && !failed_) {
      bool progress = false;
      for (std::size_t i = 0; i < moves_.size();) {
        const move one = moves_[i];
        if (is_needed(i, one.to)) {
          ++i;
          continue;
        }
        copy(one.to, one.from);
        moves_[i] = moves_[moves_.size() - 1U];
        const auto removed = moves_.try_pop_back();
        check(removed);
        progress = true;
      }
      if (!progress) {
        // Every destination is still to be read. One is read from a copy instead; its whole circle ends before the
        // next.
        const place first = moves_[0].to;
        copy(work_2, first);
        for (move &each : moves_) {
          if (each.from.same(first)) {
            each.from = in_register(work_2);
          }
        }
      }
    }
  }

  // --- Integers ---

  /**
   * @brief `op to, a, b`, in one instruction, or more for a constant that is loaded into @p other. Then @p f is `keep`
   * for that, unless it is `any`.
   */
  void alu(alu_op op, flags f, reg to, reg a, const place &b, reg other) noexcept {
    const flags load = f == flags::any ? flags::any : flags::keep;
    if (b.is_constant() && alu_immediate(op, f, to, a, b.bits)) {
      return;
    }
    const reg r = in_some_register(b, other, load);
    e_.alu(op, f, to, a, r);
  }
  [[nodiscard]] bool alu_immediate(alu_op op, flags f, reg to, reg a, std::uint32_t n) noexcept {
    const bool sums = op == alu_op::add || op == alu_op::sub;
    if (sums ? (f == flags::set ? arch::thumb::can_add_and_set(n) : arch::thumb::can_add(n)) : bool(immediate(n))) {
      e_.alu(op, f, to, a, n);
      return true;
    }
    if (op == alu_op::and_ && f != flags::set && (n & (n + 1U)) == 0U) {
      e_.extract(false, to, a, 0, reloco::trailing_zeros(~n)); // the lowest bits
      return true;
    }
    const alu_op opposite = op == alu_op::and_  ? alu_op::bic
                            : op == alu_op::orr ? alu_op::orn
                            : op == alu_op::adc ? alu_op::sbc
                            : op == alu_op::sbc ? alu_op::adc
                                                : op;
    if (opposite != op && immediate(~n)) {
      e_.alu(opposite, f, to, a, ~n);
      return true;
    }
    return false;
  }

  void integer(const ir::instruction &in) noexcept {
    switch (static_cast<ir::int_op>(in.sub)) {
    case ir::int_op::add:
      return two_operands(in, alu_op::add);
    case ir::int_op::sub:
      return two_operands(in, alu_op::sub);
    case ir::int_op::and_:
      return two_operands(in, alu_op::and_);
    case ir::int_op::or_:
      return two_operands(in, alu_op::orr);
    case ir::int_op::xor_:
      return two_operands(in, alu_op::eor);
    case ir::int_op::mul:
      return product(in);
    case ir::int_op::umulh:
      return upper_product(in, false);
    case ir::int_op::smulh:
      return upper_product(in, true);
    case ir::int_op::udiv:
      return division(in, false, false);
    case ir::int_op::sdiv:
      return division(in, true, false);
    case ir::int_op::urem:
      return division(in, false, true);
    case ir::int_op::srem:
      return division(in, true, true);
    case ir::int_op::shl:
      return shift(in, shift_op::lsl);
    case ir::int_op::lshr:
      return shift(in, shift_op::lsr);
    case ir::int_op::ashr:
      return shift(in, shift_op::asr);
    case ir::int_op::rotl:
      return rotate(in, true);
    case ir::int_op::rotr:
      return rotate(in, false);
    case ir::int_op::umin:
      return choice(in, cond::below, false);
    case ir::int_op::umax:
      return choice(in, cond::above, false);
    case ir::int_op::smin:
      return choice(in, cond::less, true);
    case ir::int_op::smax:
      return choice(in, cond::greater, true);
    }
  }

  void two_operands(const ir::instruction &in, alu_op op) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    for (const std::size_t i : {std::size_t{1}, std::size_t{0}}) {
      if (op == alu_op::add && takes(in, i, opcode::integer)) {
        const reg a = in_some_register(operand(in, 1U - i), work);
        const shifted b = shifted_operand(word(in, i), work_2);
        e_.alu(op, flags::any, x, a, b);
        copy(to, in_register(x));
        return;
      }
    }
    place a = operand(in, 0);
    place b = operand(in, 1);
    if (a.is_constant() && op != alu_op::sub) {
      std::swap(a, b);
    }
    if (op == alu_op::sub && a.is_constant() && immediate(a.bits)) {
      const reg r = in_some_register(b, work);
      e_.alu(alu_op::rsb, flags::any, x, r, a.bits);
    } else if (op == alu_op::eor && b.is_constant() && b.bits == ~std::uint32_t{0}) {
      const reg r = in_some_register(a, work);
      e_.invert(flags::any, x, shifted{r});
    } else {
      const reg r = in_some_register(a, work);
      alu(op, flags::any, x, r, b, work_2);
    }
    if (op == alu_op::add || op == alu_op::sub) {
      extend(in.of, x, x);
    }
    copy(to, in_register(x));
  }

  void product(const ir::instruction &in) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    const reg a = in_some_register(operand(in, 0), work);
    const reg b = in_some_register(operand(in, 1), work_2);
    e_.multiply(flags::any, x, a, b);
    extend(in.of, x, x);
    copy(to, in_register(x));
  }

  void upper_product(const ir::instruction &in, bool is_signed) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    const reg a = is_signed ? with_sign(in.of, operand(in, 0), work) : in_some_register(operand(in, 0), work);
    const reg b = is_signed ? with_sign(in.of, operand(in, 1), work_2) : in_some_register(operand(in, 1), work_2);
    const unsigned bits = bits_of(in.of);
    if (bits == 32U) {
      e_.multiply_long(is_signed ? long_op::smull : long_op::umull, work_3, x, a, b);
    } else {
      e_.multiply(flags::any, x, a, b);
      e_.extract(false, x, x, bits, bits);
    }
    copy(to, in_register(x));
  }

  /** @brief The CPU may be set up to fault on division by 0, so that is left out. */
  void division(const ir::instruction &in, bool is_signed, bool rest) noexcept {
    const place to = result(in);
    const place by = operand(in, 1);
    const reg a = is_signed ? with_sign(in.of, operand(in, 0), work) : in_some_register(operand(in, 0), work);
    const reg b = is_signed ? with_sign(in.of, by, work_2) : in_some_register(by, work_2);
    const bool may_be_zero = !by.is_constant() || by.bits == 0U;
    if (may_be_zero) {
      e_.compare(b, 0);
    }
    if (rest) {
      if (may_be_zero) {
        e_.if_then(cond::not_equal, 2, 1);
      }
      e_.divide(is_signed, work_3, a, b);
      e_.multiply_subtract(work, work_3, b, a);
      if (may_be_zero) {
        e_.move(work, a);
      }
    } else {
      if (may_be_zero) {
        e_.if_then(cond::not_equal, 1, 1);
      }
      e_.divide(is_signed, work, a, b);
      if (may_be_zero) {
        e_.move_immediate(work, ~std::uint32_t{0}, flags::keep);
      }
    }
    extend(in.of, work, work);
    copy(to, in_register(work));
  }

  /** @brief The amount of a shift of @p t, modulo its bits. Registers are for others than `ror`, which does it itself.
   */
  [[nodiscard]] reg amount(type t, const place &by, reg other) noexcept {
    const reg r = in_some_register(by, other);
    e_.alu(alu_op::and_, flags::any, other, r, bits_of(t) - 1U);
    return other;
  }

  void shift(const ir::instruction &in, shift_op op) noexcept {
    const place to = result(in);
    const place by = operand(in, 1);
    const bool is_signed = op == shift_op::asr;
    const reg x = last_register(to);
    const reg n = by.is_constant() ? work_2 : amount(in.of, by, work_2);
    const reg a = is_signed ? with_sign(in.of, operand(in, 0), work) : in_some_register(operand(in, 0), work);
    if (by.is_constant()) {
      const auto by_n = static_cast<std::uint8_t>(by.bits % bits_of(in.of));
      e_.shift(by_n == 0U ? shift_op::lsl : op, flags::any, x, a, by_n);
    } else {
      e_.shift(op, flags::any, x, a, n);
    }
    if (is_signed || op == shift_op::lsl) {
      extend(in.of, x, x);
    }
    copy(to, in_register(x));
  }

  void rotate(const ir::instruction &in, bool left) noexcept {
    const place to = result(in);
    const place by = operand(in, 1);
    const unsigned bits = bits_of(in.of);
    const reg x = last_register(to);
    if (bits == 1U) {
      copy(to, operand(in, 0));
      return;
    }
    reg n = work_2;
    if (!by.is_constant()) {
      n = in_some_register(by, work_2);
      if (left) {
        e_.alu(alu_op::rsb, flags::any, work_2, n, 0);
        n = work_2;
      }
    }
    reg a = in_some_register(operand(in, 0), work);
    // With copies above, turning all 32 bits turns each of them.
    for (unsigned have = bits; have < 32U; have *= 2U) {
      e_.alu(alu_op::orr, flags::any, work, a, shifted{a, shift_op::lsl, static_cast<std::uint8_t>(have)});
      a = work;
    }
    if (by.is_constant()) {
      const std::uint32_t right = (left ? 0U - by.bits : by.bits) % bits;
      e_.shift(right == 0U ? shift_op::lsl : shift_op::ror, flags::any, x, a, static_cast<std::uint8_t>(right));
    } else {
      e_.shift(shift_op::ror, flags::any, x, a, n);
    }
    extend(in.of, x, x);
    copy(to, in_register(x));
  }

  /** @brief The first operand if @p first holds between the two, or else the second. */
  void choice(const ir::instruction &in, cond first, bool is_signed) noexcept {
    const bool extends = is_signed && bits_of(in.of) < 32U;
    const reg a = extends ? with_sign(in.of, operand(in, 0), work) : in_some_register(operand(in, 0), work);
    const reg b = extends ? with_sign(in.of, operand(in, 1), work_2) : in_some_register(operand(in, 1), work_2);
    e_.compare(a, b);
    e_.if_then(first, 1, 1);
    e_.move(work_3, a);
    e_.move(work_3, b);
    if (extends) {
      extend(in.of, work_3, work_3);
    }
    copy(result(in), in_register(work_3));
  }

  void unary(const ir::instruction &in) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    const unsigned bits = bits_of(in.of);
    const reg a = in_some_register(operand(in, 0), work);
    switch (static_cast<ir::int_unary_op>(in.sub)) {
    case ir::int_unary_op::neg:
      e_.alu(alu_op::rsb, flags::any, x, a, 0);
      extend(in.of, x, x);
      break;
    case ir::int_unary_op::not_:
      e_.invert(flags::any, x, shifted{a});
      extend(in.of, x, x);
      break;
    case ir::int_unary_op::clz:
      e_.bits(bit_op::clz, x, a);
      if (bits < 32U) {
        e_.alu(alu_op::sub, flags::any, x, x, 32U - bits);
      }
      break;
    case ir::int_unary_op::ctz:
      if (bits < 32U) {
        e_.alu(alu_op::orr, flags::any, work, a, std::uint32_t{1} << bits);
        e_.bits(bit_op::rbit, x, work);
      } else {
        e_.bits(bit_op::rbit, x, a);
      }
      e_.bits(bit_op::clz, x, x);
      break;
    case ir::int_unary_op::popcnt:
      count_bits(x, a, bits);
      break;
    case ir::int_unary_op::bswap:
      e_.bits(bits == 16U ? bit_op::rev16 : bit_op::rev, x, a);
      break;
    }
    copy(to, in_register(x));
  }

  /** @brief The sums of 2, 4 and 8 bits next to each other, and then of all bytes. */
  void count_bits(reg to, reg from, unsigned bits) noexcept {
    if (bits == 1U) {
      copy(to, in_register(from));
      return;
    }
    e_.alu(alu_op::and_, flags::any, work_2, from, 0xAAAAAAAAU);
    e_.alu(alu_op::sub, flags::any, work, from, shifted{work_2, shift_op::lsr, 1});
    e_.alu(alu_op::and_, flags::any, work_2, work, 0xCCCCCCCCU);
    e_.alu(alu_op::and_, flags::any, work, work, 0x33333333U);
    e_.alu(alu_op::add, flags::any, work, work, shifted{work_2, shift_op::lsr, 2});
    e_.alu(alu_op::add, flags::any, work, work, shifted{work, shift_op::lsr, 4});
    e_.alu(alu_op::and_, flags::any, work, work, 0x0F0F0F0FU);
    e_.move_immediate(work_2, 0x01010101U, flags::any);
    e_.multiply(flags::any, work, work, work_2);
    e_.shift(shift_op::lsr, flags::any, to, work, 24);
  }

  // --- Results with a flag ---

  /** @brief The second result is whether @p c holds. Leaves the flags alone. */
  void set_flag(const ir::instruction &in, cond c) noexcept {
    const std::uint32_t v = in.first_result + 1U;
    if (chosen_.in_flags(v)) {
      flag_ = c;
      return;
    }
    if (chosen_.uses(v) == 0U) {
      return;
    }
    const place to = result(in, 1);
    const reg x = last_register(to);
    e_.if_then(c, 1, 1);
    e_.move_immediate(x, 1, flags::keep);
    e_.move_immediate(x, 0, flags::keep);
    copy(to, in_register(x));
  }

  void overflow(const ir::instruction &in) noexcept {
    const auto op = static_cast<ir::overflow_op>(in.sub);
    const bool is_signed = op != ir::overflow_op::umul;
    const bool sums = op == ir::overflow_op::sadd || op == ir::overflow_op::ssub;
    const unsigned bits = bits_of(in.of);
    const place second = operand(in, 1);
    const reg a = is_signed ? with_sign(in.of, operand(in, 0), work) : in_some_register(operand(in, 0), work);
    if (bits == 32U && sums) {
      const place to = result(in);
      const reg x = last_register(to);
      alu(op == ir::overflow_op::sadd ? alu_op::add : alu_op::sub, flags::set, x, a, second, work_2);
      copy(to, in_register(x));
      set_flag(in, cond::overflow);
      return;
    }
    const reg b = is_signed ? with_sign(in.of, second, work_2) : in_some_register(second, work_2);
    if (bits == 32U) {
      e_.multiply_long(is_signed ? long_op::smull : long_op::umull, work_3, work, a, b);
      if (is_signed) {
        e_.compare(work, shifted{work_3, shift_op::asr, 31});
      } else {
        e_.compare(work, 0);
      }
      copy(result(in), in_register(work_3));
      set_flag(in, cond::not_equal);
      return;
    }
    // The exact result, which is compared with what is left of it.
    if (sums) {
      e_.alu(op == ir::overflow_op::sadd ? alu_op::add : alu_op::sub, flags::any, work_3, a, b);
    } else {
      e_.multiply(flags::any, work_3, a, b);
    }
    if (is_signed) {
      extend_sign(in.of, work, work_3);
    } else {
      extend(in.of, work, work_3);
    }
    e_.compare(work, work_3);
    e_.extract(false, work_3, work_3, 0, bits);
    copy(result(in), in_register(work_3));
    set_flag(in, cond::not_equal);
  }

  void with_carry(const ir::instruction &in, bool subtracts) noexcept {
    const place a = operand(in, 0);
    const place b = operand(in, 1);
    if (bits_of(in.of) < 32U) {
      short_with_carry(in, subtracts);
      return;
    }
    const std::uint32_t carry = word(in, 2);
    const bool continues = chosen_.in_flags(carry);
    const place from = continues ? place{} : home(carry);
    const bool starts = !continues && from.is_constant() && from.bits == 0U;
    if (!continues && !starts) {
      const reg c = in_some_register(from, work);
      // The CPU's carry is the opposite of a borrow.
      if (subtracts) {
        e_.alu(alu_op::rsb, flags::set, work, c, 0);
      } else {
        e_.compare(c, 1);
      }
    }
    const cond gives = subtracts ? cond::below : cond::above_equal;
    const reg x = in_some_register(a, work, flags::keep);
    if (chosen_.uses(in.first_result) == 0U && subtracts && starts) {
      compare_with(x, b, work_2);
      set_flag(in, gives);
      return;
    }
    const place to = result(in);
    const reg sum = last_register(to);
    const alu_op op = subtracts ? (starts ? alu_op::sub : alu_op::sbc) : (starts ? alu_op::add : alu_op::adc);
    alu(op, flags::set, sum, x, b, work_2);
    copy(to, in_register(sum));
    set_flag(in, gives);
  }

  /** @brief With room above for the carry. */
  void short_with_carry(const ir::instruction &in, bool subtracts) noexcept {
    const unsigned bits = bits_of(in.of);
    const alu_op op = subtracts ? alu_op::sub : alu_op::add;
    const reg a = in_some_register(operand(in, 0), work);
    alu(op, flags::any, work_3, a, operand(in, 1), work_2);
    alu(op, flags::any, work_3, work_3, operand(in, 2), work_2);
    if (chosen_.uses(in.first_result + 1U) != 0U) {
      e_.extract(false, work, work_3, bits, 1); // for a difference, a part of the sign
      const reg flag = work;
      copy_result(in, 1, flag);
    }
    e_.extract(false, work, work_3, 0, bits);
    copy_result(in, 0, work);
  }
  void copy_result(const ir::instruction &in, std::uint32_t i, reg from) noexcept {
    const place to = result(in, i);
    copy(to, in_register(from));
  }

  // --- Conditions ---

  [[nodiscard]] static constexpr cond condition_of(ir::int_cond c) noexcept {
    switch (c) {
    case ir::int_cond::eq:
      return cond::equal;
    case ir::int_cond::ne:
      return cond::not_equal;
    case ir::int_cond::ult:
      return cond::below;
    case ir::int_cond::ule:
      return cond::below_equal;
    case ir::int_cond::ugt:
      return cond::above;
    case ir::int_cond::uge:
      return cond::above_equal;
    case ir::int_cond::slt:
      return cond::less;
    case ir::int_cond::sle:
      return cond::less_equal;
    case ir::int_cond::sgt:
      return cond::greater;
    case ir::int_cond::sge:
      return cond::greater_equal;
    }
    return cond::equal;
  }

  void compare_with(reg a, const place &b, reg other) noexcept {
    if (b.is_constant() && arch::thumb::can_add_and_set(b.bits)) {
      e_.compare(a, b.bits);
      return;
    }
    const reg r = in_some_register(b, other);
    e_.compare(a, r);
  }

  /** @brief Compares; what is returned holds if the `icmp` does. */
  [[nodiscard]] cond compare(const ir::instruction &in) noexcept {
    const auto c = static_cast<ir::int_cond>(in.sub);
    const unsigned bits = bits_of(in.of);
    const place a = operand(in, 0);
    const place b = operand(in, 1);
    if (c >= ir::int_cond::slt && bits < 32U) {
      const reg x = with_sign(in.of, a, work);
      if (b.is_constant()) {
        compare_with(x, number(static_cast<std::uint32_t>(ir::eval_sext(in.of, type::i32, b.bits))), work_2);
      } else {
        const reg y = with_sign(in.of, b, work_2);
        e_.compare(x, y);
      }
    } else {
      const reg x = in_some_register(a, work);
      compare_with(x, b, work_2);
    }
    return condition_of(c);
  }

  /** @brief Tests the `i1` @p v; what is returned holds if it is true. May change all registers to work with. */
  [[nodiscard]] cond condition(std::uint32_t v) noexcept {
    if (const reloco::optional<ir::instruction> by = chosen_.absorbed(f_, v)) {
      if (by.value().op == opcode::icmp) {
        return compare(by.value());
      }
      if (by.value().op == opcode::integer) { // the opposite of something
        const std::uint32_t inner = word(by.value(), 0);
        const reloco::optional<ir::instruction> compares = chosen_.absorbed(f_, inner);
        const cond c = compares && compares.value().op == opcode::icmp ? compare(compares.value()) : tested(inner);
        return arch::thumb::negate(c);
      }
    }
    return tested(v);
  }
  [[nodiscard]] cond tested(std::uint32_t v) noexcept {
    if (chosen_.in_flags(v)) {
      return flag_;
    }
    const reg r = in_some_register(home(v), work);
    e_.compare(r, 0);
    return cond::not_equal;
  }

  void comparison(const ir::instruction &in) noexcept {
    const cond c = compare(in);
    const place to = result(in);
    const reg x = last_register(to);
    e_.if_then(c, 1, 1);
    e_.move_immediate(x, 1, flags::keep);
    e_.move_immediate(x, 0, flags::keep);
    copy(to, in_register(x));
  }

  /** @brief The flags stay as they are, for the next one. */
  void select(const ir::instruction &in) noexcept {
    const cond c = condition(word(in, 0));
    const place to = result(in);
    const place a = operand(in, 1);
    const place b = operand(in, 2);
    const reg x = last_register(to);
    if (to.where == place::kind::reg && a.is(to.in)) {
      replace_if(arch::thumb::negate(c), x, b);
      return;
    }
    copy(x, b, flags::keep);
    replace_if(c, x, a);
    copy(to, in_register(x));
  }
  void replace_if(cond c, reg to, const place &by) noexcept {
    if (by.is(to)) {
      return;
    }
    const std::uint32_t n = by.bits;
    if (by.is_constant() && n > 0xFFFFU && !immediate(n) && !immediate(~n)) { // would take two instructions
      e_.move_immediate(work_2, n, flags::keep);
      e_.if_then(c);
      e_.move(to, work_2);
      return;
    }
    e_.if_then(c);
    copy(to, by, flags::keep);
  }

  // --- Conversions and addresses ---

  void convert(const ir::instruction &in) noexcept {
    const type from = f_.values()[word(in, 0)].of;
    const place to = result(in);
    const reg x = last_register(to);
    const reg a = in_some_register(operand(in, 0), work);
    if (in.op == opcode::sext) {
      extend_sign(from, x, a);
      extend(in.of, x, x);
    } else if (in.op == opcode::trunc) {
      extend(in.of, x, a);
    } else {
      copy(x, in_register(a));
    }
    copy(to, in_register(x));
  }

  /** @brief The operand @p i of @p in is absorbed, and made by @p op. */
  [[nodiscard]] bool takes(const ir::instruction &in, std::size_t i, opcode op) const noexcept {
    const reloco::optional<ir::instruction> inner = chosen_.absorbed(f_, word(in, i));
    return inner && inner.value().op == op;
  }
  /** @brief @p v, which may be an absorbed shift to the left, or anything else. */
  [[nodiscard]] shifted shifted_operand(std::uint32_t v, reg other) noexcept {
    shifted s;
    const reloco::optional<ir::instruction> by = chosen_.absorbed(f_, v);
    if (by && by.value().op == opcode::integer) {
      s.amount = static_cast<std::uint8_t>(home(word(by.value(), 1)).bits);
      v = word(by.value(), 0);
    }
    s.r = in_some_register(home(v), other);
    return s;
  }

  void pointer(const ir::instruction &in) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    const place by = operand_or_shift(in);
    const reg base = in_some_register(operand(in, 0), work);
    if (takes(in, 1, opcode::integer)) {
      const shifted index = shifted_operand(word(in, 1), work_2);
      e_.alu(alu_op::add, flags::any, x, base, index);
    } else if (in.op == opcode::ptradd_s && by.is_constant()) {
      const auto n = static_cast<std::uint32_t>(ir::eval_sext(in.of, type::i32, by.bits));
      alu(alu_op::add, flags::any, x, base, number(n), work_2);
    } else if (in.op == opcode::ptradd_s) {
      const reg index = with_sign(in.of, by, work_2);
      e_.alu(alu_op::add, flags::any, x, base, index);
    } else {
      alu(alu_op::add, flags::any, x, base, by, work_2);
    }
    copy(to, in_register(x));
  }
  /** @brief The index, unless it is shifted. */
  [[nodiscard]] place operand_or_shift(const ir::instruction &in) const noexcept {
    return takes(in, 1, opcode::integer) ? place{} : operand(in, 1);
  }

  // --- Memory ---

  void memory_access(const ir::instruction &in) noexcept {
    const bool stores = in.op == opcode::store;
    const std::size_t pointer_at = stores ? 3U : 2U;
    const bool has_slow = in.flags.contains(ir::attribute::has_slow);
    label back{};
    if (has_slow) {
      const cond fast = condition(word(in, pointer_at + 1U));
      back = detour_unless(fast, static_cast<std::uint32_t>(pointer_at + 2U));
    }
    const bool swaps = in.flags.contains(ir::attribute::big) && bits_of(in.of) > 8U;
    const access how = access_of(in.of);
    const bit_op swap = in.of == type::i16 ? bit_op::rev16 : bit_op::rev;
    const place to = stores ? place{} : result(in);
    reg x = last_register(to);
    if (stores) {
      x = in_some_register(operand(in, 2), work_3);
      if (swaps) {
        e_.bits(swap, work_3, x);
        x = work_3;
      }
    }
    transfer(how, stores, x, word(in, pointer_at), static_cast<std::int32_t>(word(in, 1)));
    if (!stores) {
      if (swaps) {
        e_.bits(swap, x, x);
      }
      copy(to, in_register(x));
    }
    if (has_slow) {
      e_.bind(back);
    }
  }

  void transfer(access how, bool stores, reg x, std::uint32_t pointer, std::int32_t offset) noexcept {
    const reloco::optional<ir::instruction> sum = chosen_.absorbed(f_, pointer);
    if (sum) {
      const reg base = in_some_register(home(word(sum.value(), 0)), work);
      const shifted index = shifted_operand(word(sum.value(), 1), work_2);
      if (stores) {
        e_.store(how, x, base, index.r, index.amount);
      } else {
        e_.load(how, x, base, index.r, index.amount);
      }
      return;
    }
    reg base = in_some_register(home(pointer), work);
    if (!arch::thumb::reaches(offset)) {
      alu(alu_op::add, flags::any, work, base, number(static_cast<std::uint32_t>(offset)), work_2);
      base = work;
      offset = 0;
    }
    if (stores) {
      e_.store(how, x, base, offset);
    } else {
      e_.load(how, x, base, offset);
    }
  }

  // --- Slow blocks ---

  /** @brief Goes to a slow block if @p c does not hold; the label is where that comes back to. */
  [[nodiscard]] label detour_unless(cond c, std::uint32_t target) noexcept {
    const std::uint32_t to = word(f_.instructions()[at_], target);
    stub s;
    s.what = stub::kind::detour;
    s.from = e_.new_label();
    s.instruction = at_;
    s.target = target;
    s.site = static_cast<std::uint32_t>(sites_.size());
    const site back{e_.new_label(), at_, first_site_[to]};
    first_site_[to] = s.site;
    const auto kept = sites_.try_push_back(back);
    check(kept);
    const auto added = stubs_.try_push_back(s);
    check(added);
    e_.jump_if(arch::thumb::negate(c), s.from);
    return back.back;
  }

  void detour(const ir::instruction &in) noexcept {
    const cond c = condition(word(in, 0));
    const label back = detour_unless(c, 2);
    copy(result(in), operand(in, 1));
    e_.bind(back);
  }

  /** @brief Saves what the slow block @p b changes, and takes its arguments. */
  void enter_slow(std::uint32_t b) noexcept {
    for (std::uint32_t left = homes_.changed_by(b); left != 0U; left &= left - 1U) {
      const unsigned r = reloco::trailing_zeros(left);
      copy(saved(r), in_register(static_cast<reg>(r)));
    }
    const ir::block_info &info = f_.blocks()[b];
    for (std::uint32_t i = 0; i < info.shape.parameter_count; ++i) {
      jump_over_literals();
      copy(home(info.first_parameter + i), passed(i));
    }
  }

  void resume(const ir::instruction &in) noexcept {
    for (std::uint32_t i = 0; i < in.operand_count; ++i) {
      jump_over_literals();
      copy(passed(i), operand(in, i));
    }
    for (std::uint32_t left = homes_.changed_by(in.parent); left != 0U; left &= left - 1U) {
      const unsigned r = reloco::trailing_zeros(left);
      copy(static_cast<reg>(r), saved(r));
    }
    if (first_site_[in.parent] == none) {
      e_.trap(); // nothing leads here
    }
    for (std::uint32_t s = first_site_[in.parent]; s != none; s = sites_[s].next) {
      const site to = sites_[s];
      const label another = e_.new_label();
      if (to.next != none) {
        e_.load(access::w32, work, reg::sp, site_number());
        compare_with(work, number(s), work_2);
        e_.jump_if(cond::not_equal, another);
      }
      const ir::instruction &from = f_.instructions()[to.instruction];
      for (std::uint32_t i = 0; i < from.result_count; ++i) {
        copy(result(from, i), passed(i));
      }
      e_.jump(to.back);
      literals_if_far();
      e_.bind(another);
    }
  }

  // --- Control ---

  /** @brief Moves for the arguments of the target that starts with the operand @p at. */
  void pass_arguments(const ir::instruction &in, std::uint32_t at) noexcept {
    const ir::block_info &to = f_.blocks()[word(in, at)];
    for (std::uint32_t i = 0; i < to.shape.parameter_count; ++i) {
      add_move(home(to.first_parameter + i), operand(in, std::size_t{at} + 2U + i));
    }
  }
  [[nodiscard]] bool needs_moves(const ir::instruction &in, std::uint32_t at) noexcept {
    pass_arguments(in, at);
    const bool some = !moves_.empty();
    moves_.clear();
    return some;
  }
  void go_to(const ir::instruction &in, std::uint32_t at) noexcept {
    pass_arguments(in, at);
    do_moves();
    if (word(in, at) != next_block_) {
      e_.jump(blocks_[word(in, at)]);
    }
  }
  /** @brief Jumps to a target if @p c holds, through a stub if that needs moves. */
  void go_to_if(cond c, const ir::instruction &in, std::uint32_t at) noexcept {
    if (!needs_moves(in, at)) {
      e_.jump_if(c, blocks_[word(in, at)]);
      return;
    }
    stub s;
    s.from = e_.new_label();
    s.instruction = at_;
    s.target = at;
    const auto added = stubs_.try_push_back(s);
    check(added);
    e_.jump_if(c, s.from);
  }
  void branch(const ir::instruction &in) noexcept {
    const cond c = condition(word(in, 0));
    const std::uint32_t otherwise = word(in, 2) + 3U;
    // The way that needs no moves, or is not next, is the jump.
    const bool invert = word(in, 1) == next_block_ || (needs_moves(in, 1) && !needs_moves(in, otherwise));
    go_to_if(invert ? arch::thumb::negate(c) : c, in, invert ? otherwise : 1U);
    go_to(in, invert ? 1U : otherwise);
  }

  void emit_stubs() noexcept {
    if (!stubs_.empty()) {
      position(source_position::unknown);
    }
    for (std::size_t each = 0; each < stubs_.size() && !failed_; ++each) {
      const stub s = stubs_[each];
      const ir::instruction in = f_.instructions()[s.instruction];
      e_.bind(s.from);
      if (s.what == stub::kind::leave) {
        pass_arguments(in, s.target);
        do_moves();
      } else {
        const std::uint32_t count = word(in, std::size_t{s.target} + 1U);
        for (std::uint32_t i = 0; i < count; ++i) {
          jump_over_literals();
          copy(passed(i), operand(in, std::size_t{s.target} + 2U + i));
        }
        e_.move_immediate(work, s.site, flags::any);
        e_.store(access::w32, work, reg::sp, site_number());
      }
      e_.jump(blocks_[word(in, s.target)]);
      literals_if_far();
    }
    stubs_.clear();
  }

  // --- Calls ---

  /** @brief Moves the arguments of a call to where @p callee takes them; @p in_place are its words on the stack. */
  void pass_to(const ir::instruction &in, ir::symbol callee, bool in_place) noexcept {
    static_cast<void>(place_arguments(callee));
    for (std::uint32_t i = 0; i + 1U < in.operand_count && !failed_; ++i) {
      const std::uint32_t at = words_[i];
      const place to = at < passed_in_registers ? in_register(static_cast<reg>(at))
                       : in_place               ? incoming(at - passed_in_registers)
                                                : on_stack(bytes(at - passed_in_registers));
      add_move(to, operand(in, i + std::size_t{1}));
    }
    do_moves();
  }

  /** @brief The results are in r0 to r3 after it, or else in memory from the returned word of the frame on. */
  [[nodiscard]] std::uint32_t call_with(const ir::instruction &in, ir::symbol callee) noexcept {
    const std::uint32_t words = place_arguments(callee);
    const std::uint32_t area = words_on_stack(words) + words_on_stack(words) % 2U;
    pass_to(in, callee, false);
    if (returns_struct(callee)) {
      e_.alu(alu_op::add, flags::any, reg::r0, reg::sp, static_cast<std::uint32_t>(bytes(area)));
    }
    if (m_.symbols()[callee.index].kind == ir::symbol_kind::external) {
      const literal l{e_.new_label(), callee};
      const auto added = literals_.try_push_back(l);
      check(added);
      if (literals_.size() == 1U) {
        first_literal_ = e_.size();
      }
      e_.load_word(work, l.at);
      e_.call(work);
    } else {
      e_.call(functions_[callee.index]);
    }
    return area;
  }

  void call(const ir::instruction &in) noexcept {
    const ir::symbol callee{word(in, 0)};
    const std::uint32_t area = call_with(in, callee);
    const bool in_memory = returns_struct(callee);
    const std::uint32_t words = place_results(callee);
    if (!in_memory && words > passed_in_registers) {
      refuse("the call has more results than there are registers for them");
      return;
    }
    for (std::uint32_t i = 0; i < in.result_count && !failed_; ++i) {
      const std::uint32_t at = words_[i];
      const place from = in_memory ? on_stack(bytes(std::size_t{area} + at)) : in_register(static_cast<reg>(at));
      if (!is_internal(callee)) {
        clear_above(f_.values()[std::size_t{in.first_result} + i].of, from);
      }
      add_move(result(in, i), from);
    }
    do_moves();
  }

  /** @brief Both functions are internal, by the rules of the IR. */
  void tail_call(const ir::instruction &in) noexcept {
    const ir::symbol callee{word(in, 0)};
    const std::uint32_t own = place_arguments(f_.self());
    const std::uint32_t words = place_arguments(callee);
    if (words_on_stack(words) > words_on_stack(own)) {
      refuse("the tail call passes more arguments on the stack than its function was given");
      return;
    }
    pass_to(in, callee, true);
    epilogue(reg::lr);
    e_.jump(functions_[callee.index]);
  }
  void ret(const ir::instruction &in) noexcept {
    const std::uint32_t words = place_results(f_.self());
    if (returns_struct(f_.self())) {
      copy(work_2, result_address());
      for (std::uint32_t i = 0; i < in.operand_count && !failed_; ++i) {
        jump_over_literals();
        const reg r = in_some_register(operand(in, i), work);
        e_.store(access::w32, r, work_2, bytes(words_[i]));
      }
    } else if (words > passed_in_registers) {
      refuse("the function has more results than there are registers for them");
      return;
    } else {
      for (std::uint32_t i = 0; i < in.operand_count && !failed_; ++i) {
        add_move(in_register(static_cast<reg>(words_[i])), operand(in, i));
      }
      do_moves();
    }
    epilogue(reg::pc);
  }

  // --- Addresses of externals, after the code that needs them ---

  void put_literals() noexcept {
    if (literals_.empty()) {
      return;
    }
    e_.align(4);
    for (std::size_t i = 0; i < literals_.size(); ++i) {
      const literal l = literals_[i];
      e_.bind(l.at);
      const auto added = out_.addresses.try_push_back(address_slot{static_cast<std::uint32_t>(e_.size()), l.to});
      check(added);
      e_.word(0);
    }
    literals_.clear();
  }
  /** @brief Where control does not get: they can be here, before the first is too far away. */
  void literals_if_far() noexcept {
    if (!literals_.empty() && e_.size() - first_literal_ > 1024U) {
      put_literals();
    }
  }
  /** @brief The same in the middle of a block, or of many moves. Leaves the flags alone. */
  void jump_over_literals() noexcept {
    if (!literals_.empty() && e_.size() - first_literal_ > 2048U) {
      const label after = e_.new_label();
      e_.jump(after);
      put_literals();
      e_.bind(after);
    }
  }

  // --- Everything ---

  void instruction(const ir::instruction &in) noexcept {
    switch (in.op) {
    case opcode::integer:
      return integer(in);
    case opcode::unary:
      return unary(in);
    case opcode::icmp:
      return comparison(in);
    case opcode::overflow:
      return overflow(in);
    case opcode::add_carry:
      return with_carry(in, false);
    case opcode::sub_borrow:
      return with_carry(in, true);
    case opcode::select:
      return select(in);
    case opcode::zext:
    case opcode::sext:
    case opcode::trunc:
      return convert(in);
    case opcode::ptradd:
    case opcode::ptradd_s:
      return pointer(in);
    case opcode::load:
    case opcode::store:
      return memory_access(in);
    case opcode::detour:
      return detour(in);
    case opcode::call:
      return call(in);
    case opcode::guard: {
      const cond c = condition(word(in, 0));
      return go_to_if(arch::thumb::negate(c), in, 1);
    }
    case opcode::source:
      return position(word(in, 0));
    case opcode::br:
      return go_to(in, 0);
    case opcode::br_if:
      return branch(in);
    case opcode::ret:
      return ret(in);
    case opcode::tail_call:
      return tail_call(in);
    case opcode::resume:
      return resume(in);
    case opcode::trap:
      return e_.trap();
    }
  }

  void position(std::uint32_t source) noexcept {
    const auto added = out_.positions.try_push_back(source_position{static_cast<std::uint32_t>(e_.size()), source});
    check(added);
  }

  void all_blocks() noexcept {
    const auto reserved = blocks_.try_reserve(f_.blocks().size());
    check(reserved);
    const auto resized = first_site_.try_resize(f_.blocks().size(), none);
    check(resized);
    for (std::size_t i = 0; i < f_.blocks().size() && !failed_; ++i) {
      const label l = e_.new_label();
      const auto added = blocks_.try_push_back(l);
      check(added);
    }
    ir::block_kind before = ir::block_kind::normal;
    for (std::size_t i = 0; i < homes_.order().size() && !failed_; ++i) {
      block_ = homes_.order()[i];
      const ir::block_info &info = f_.blocks()[block_];
      next_block_ = i + 1U < homes_.order().size() ? homes_.order()[i + 1U] : none;
      if (next_block_ != none && f_.blocks()[next_block_].kind != info.kind) {
        next_block_ = none; // stubs may come between
      }
      if (info.kind != before) {
        emit_stubs(); // a slow block has to know all places it comes back to
        before = info.kind;
      }
      e_.bind(blocks_[block_]);
      if (info.kind != ir::block_kind::normal) {
        position(source_position::unknown);
      }
      if (info.kind == ir::block_kind::slow) {
        enter_slow(block_);
      }
      for (at_ = info.first; at_ != none && !failed_; at_ = f_.instructions()[at_].next) {
        const ir::instruction in = f_.instructions()[at_];
        if (!chosen_.is_absorbed(at_)) {
          jump_over_literals();
          instruction(in);
        }
      }
    }
    emit_stubs();
  }

  encoder &e_;
  const ir::module &before_;
  const ir::module &m_;
  const ir::function &f_;
  reloco::span<const label> functions_;
  thumb_options options_;
  machine_code &out_;
  selection chosen_;
  allocation homes_;
  reloco::vector<label> blocks_;
  reloco::vector<move> moves_;
  reloco::vector<stub> stubs_;
  reloco::vector<site> sites_;
  reloco::vector<std::uint32_t> first_site_; ///< By block.
  reloco::vector<literal> literals_;         ///< Those that are not in the code yet.
  reloco::vector<std::uint32_t> words_;      ///< See `place_arguments` and `place_results`.
  std::size_t first_literal_ = 0;            ///< Where the first of `literals_` is loaded.
  std::size_t passed_at_ = 0;                ///< In words, as the next three.
  std::size_t saved_at_ = 0;
  std::size_t result_address_at_ = 0;
  std::size_t slots_at_ = 0;
  std::size_t pushed_ = 0;
  reg_list kept_{};
  std::int32_t frame_ = 0;     ///< Bytes below the saved registers.
  std::uint32_t block_ = none; ///< Being generated.
  std::uint32_t at_ = none;    ///< The instruction being generated.
  std::uint32_t next_block_ = none;
  cond flag_ = cond::equal; ///< What holds if the value that is in the flags is true.
  bool failed_ = false;
  ir::problem problem_{};
};

/** @brief Generates all functions, one after another. */
class RELOCO_OWNER module_generator {
public:
  module_generator(const ir::module &before RELOCO_LIFETIMEBOUND, const ir::module &m RELOCO_LIFETIMEBOUND,
                   reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND, const thumb_options &options) noexcept
      : before_(before), m_(m), alloc_(alloc), options_(options), e_(alloc), functions_(alloc) {}

  [[nodiscard]] reloco::expected<machine_code, ir::problem> try_generate() noexcept {
    machine_code out(alloc_, arch::arch_id::thumb);
    for (std::size_t i = 0; i < m_.symbols().size(); ++i) {
      const label l = e_.new_label();
      if (!functions_.try_push_back(l)) {
        return no_memory();
      }
    }
    for (std::uint32_t i = 0; i < m_.symbols().size(); ++i) {
      if (m_.symbols()[i].kind == ir::symbol_kind::external) {
        continue;
      }
      e_.align(4);
      e_.bind(functions_[i]);
      function_generator one(e_, before_, m_, m_.functions()[m_.symbols()[i].body], functions_, options_, out, alloc_);
      if (const auto done = one.try_generate(); !done) {
        return reloco::unexpected(done.error());
      }
    }
    if (const auto finished = e_.try_finish(); !finished) {
      if (finished.error() == reloco::error::allocation_failed) {
        return no_memory();
      }
      return reloco::unexpected(
          ir::problem{reloco::error::unsupported_operation, "a function is too long for its jumps", none, none});
    }
    for (std::size_t i = 0; i < functions_.size(); ++i) {
      const bool external = m_.symbols()[i].kind == ir::symbol_kind::external;
      if (!out.entries.try_push_back(external ? machine_code::nowhere : e_.position(functions_[i]))) {
        return no_memory();
      }
    }
    out.bytes = e_.take();
    return out;
  }

private:
  [[nodiscard]] static reloco::unexpected<ir::problem> no_memory() noexcept {
    return reloco::unexpected(ir::problem{reloco::error::allocation_failed, "out of memory", none, none});
  }

  const ir::module &before_;
  const ir::module &m_;
  reloco::allocator_ref alloc_;
  thumb_options options_;
  encoder e_;
  reloco::vector<label> functions_; ///< By symbol.
};

} // namespace detail::t32

MICROJIT_API reloco::expected<machine_code, ir::problem>
try_compile_thumb(const ir::module &m, reloco::allocator_ref alloc, const thumb_options &options) noexcept {
  for (const ir::function &f : m.functions()) {
    if (const auto fine = ir::verify(m, f, alloc); !fine) {
      return reloco::unexpected(fine.error());
    }
  }
  const auto lowered = ir::try_lower_long(m, alloc);
  if (!lowered) {
    return reloco::unexpected(lowered.error());
  }
  detail::t32::module_generator all(m, lowered.value(), alloc, options);
  return all.try_generate();
}
