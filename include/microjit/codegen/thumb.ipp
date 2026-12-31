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

// These are never the home of a value: every instruction may use them. Moves only use the first two.
inline constexpr reg work = reg::r12;
inline constexpr reg work_2 = reg::lr;
inline constexpr reg work_3 = reg::r3;

// In a function with loops for atomic accesses, these are not either. Nothing else uses them, but calls for arguments.
inline constexpr reg loop_work = reg::r2;
inline constexpr reg loop_work_2 = reg::r1;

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

/** @brief See `generator.hpp`. */
struct machine {
  using encoder = t32::encoder;
  using reg = t32::reg;
  using label = t32::label;
  using truth = cond;
  using word = std::uint32_t;
  static constexpr reg work_2 = t32::work_2;
  static constexpr register_file homes = t32::homes;
  [[nodiscard]] static constexpr cond negate(cond c) noexcept { return arch::thumb::negate(c); }
  [[nodiscard]] static constexpr std::uint64_t held(type, std::uint64_t bits) noexcept { return bits; }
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
class RELOCO_OWNER function_generator : public generator_base<function_generator, machine> {
public:
  /** @p before is the module with `i64`, and @p m what it has become. */
  function_generator(encoder &e RELOCO_LIFETIMEBOUND, const ir::module &before RELOCO_LIFETIMEBOUND,
                     const ir::module &m RELOCO_LIFETIMEBOUND, const ir::function &f RELOCO_LIFETIMEBOUND,
                     reloco::span<const label> functions RELOCO_LIFETIMEBOUND, const thumb_options &options,
                     machine_code &out RELOCO_LIFETIMEBOUND, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : generator_base(e, m, f, out, alloc), before_(before), functions_(functions), options_(options),
        literals_(alloc), words_(alloc) {}

private:
  friend generator_base;
  friend switch_writer<function_generator, label>;

  [[nodiscard]] static constexpr selection_rules rules() noexcept { return what_instructions_do(); }

  // --- Calling conventions ---

  [[nodiscard]] bool is_internal(ir::symbol s) const noexcept {
    return ir::is_called_internally(m_.symbols()[s.index].kind);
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

  // --- The frame. Above it are the registers that were pushed ---

  [[nodiscard]] place result_address() const noexcept { return own_word(0); }
  /** @brief The address of an indirect call, while its arguments take all registers. */
  [[nodiscard]] place call_address() const noexcept { return own_word(returns_struct(f_.self()) ? 1U : 0U); }
  /** @brief The arguments that this function was given on the stack. */
  [[nodiscard]] place incoming(std::size_t i) const noexcept { return on_stack(frame_ + bytes(pushed_ + i)); }
  /** @brief The word @p i of the arguments that this function was given. */
  [[nodiscard]] place given(std::uint32_t i) const noexcept {
    return i < passed_in_registers ? in_register(static_cast<reg>(i)) : incoming(i - passed_in_registers);
  }

  void lay_out_frame() noexcept {
    std::size_t outgoing = 0;
    bool keeps_address = false;
    for (const ir::instruction &in : f_.instructions()) {
      if (!ir::is_call(in.op) && !ir::is_tail_call(in.op)) {
        continue;
      }
      const ir::symbol callee{word(in, 0)};
      keeps_address = keeps_address || (ir::is_indirect(in.op) && place_arguments(callee) >= passed_in_registers);
      if (!ir::is_call(in.op)) {
        continue; // the arguments of a tail call go where those of this function are
      }
      const std::uint32_t arguments = words_on_stack(place_arguments(callee));
      const std::uint32_t results = returns_struct(callee) ? place_results(callee) : 0U;
      const std::size_t needed = std::size_t{arguments} + arguments % 2U + results;
      outgoing = outgoing < needed ? needed : outgoing;
    }
    outgoing += outgoing % 2U;
    std::size_t size = arrange_stack(outgoing, (returns_struct(f_.self()) ? 1U : 0U) + (keeps_address ? 1U : 0U));
    if (area_alignment() > 8U) {
      refuse("a stack slot needs a greater alignment than the stack has");
      return;
    }
    kept_ = reg_list{static_cast<std::uint16_t>(homes_.used() & homes.kept)};
    pushed_ = count_ones(kept_.bits) + std::size_t{1}; // lr too, which is a register to work with
    size += (size + pushed_) % 2U;                     // always a multiple of 8 bytes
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
    } else if (in.op == opcode::trunc || in.op == opcode::ptrtoint) {
      extend(in.of, x, a);
    } else {
      copy(x, in_register(a));
    }
    copy(to, in_register(x));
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

  /** @brief The address of memory in the frame. */
  void stack_slot(const ir::instruction &in) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    const std::uint32_t offset = take_area();
    e_.alu(alu_op::add, flags::any, x, reg::sp, offset);
    copy(to, in_register(x));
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

  // --- Atomics ---

  [[nodiscard]] register_file registers() const noexcept {
    constexpr std::uint32_t taken = 1U << static_cast<unsigned>(loop_work) | 1U << static_cast<unsigned>(loop_work_2);
    return registers_without(taken, [](const ir::instruction &in) {
      return in.op == opcode::atomic_cmpxchg || in.op == opcode::atomic_rmw;
    });
  }

  void atomic(const ir::instruction &in) noexcept {
    const std::uint32_t pointer_at = ir::pointer_operand(in.op);
    const bool has_slow = in.flags.contains(ir::attribute::has_slow);
    label back{};
    if (has_slow) {
      const cond fast = condition(word(in, pointer_at + 1U));
      back = detour_unless(fast, pointer_at + 2U);
    }
    switch (in.op) {
    case opcode::atomic_load:
      atomic_load(in);
      break;
    case opcode::atomic_store:
      atomic_store(in);
      break;
    case opcode::atomic_rmw:
      atomic_change(in);
      break;
    default:
      atomic_exchange(in);
      break;
    }
    if (has_slow) {
      e_.bind(back);
    }
  }

  void fence(ir::memory_order) noexcept { e_.barrier(); }

  /** @brief A register with the address of the memory. May change `work` and `work_2`. */
  [[nodiscard]] reg atomic_place(const ir::instruction &in) noexcept {
    const std::uint32_t offset = word(in, 1);
    const reg base = in_some_register(operand(in, ir::pointer_operand(in.op)), work);
    if (offset == 0U) {
      return base;
    }
    alu(alu_op::add, flags::any, work, base, number(offset), work_2);
    return work;
  }
  void barrier_if(bool needed) noexcept {
    if (needed) {
      e_.barrier();
    }
  }
  void atomic_load(const ir::instruction &in) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    transfer(access_of(in.of), false, x, word(in, 2), static_cast<std::int32_t>(word(in, 1)));
    barrier_if(ir::acquires(ir::order_of(in)));
    copy(to, in_register(x));
  }
  void atomic_store(const ir::instruction &in) noexcept {
    const ir::memory_order order = ir::order_of(in);
    const reg x = in_some_register(operand(in, 2), work_3);
    barrier_if(ir::releases(order));
    transfer(access_of(in.of), true, x, word(in, 3), static_cast<std::int32_t>(word(in, 1)));
    barrier_if(order == ir::memory_order::seq_cst);
  }

  void atomic_change(const ir::instruction &in) noexcept {
    const ir::atomic_op op = ir::atomic_op_of(in);
    const access how = access_of(in.of);
    const bool is_signed = op == ir::atomic_op::smin || op == ir::atomic_op::smax;
    const reg at = atomic_place(in);
    const reg by = is_signed ? with_sign(in.of, operand(in, 2), work_2) : in_some_register(operand(in, 2), work_2);
    barrier_if(ir::releases(ir::order_of(in)));
    const label again = e_.new_label();
    e_.bind(again);
    e_.load_exclusive(how, work_3, at);
    const reg changed = change(in, by);
    e_.store_exclusive(how, loop_work, changed, at);
    e_.compare(loop_work, 0U);
    e_.jump_if(cond::not_equal, again);
    barrier_if(ir::acquires(ir::order_of(in)));
    copy_result(in, 0, work_3);
  }
  /** @brief A register with what to store for `work_3`, which was loaded. */
  [[nodiscard]] reg change(const ir::instruction &in, reg by) noexcept {
    const ir::atomic_op op = ir::atomic_op_of(in);
    switch (op) {
    case ir::atomic_op::xchg:
      return by;
    case ir::atomic_op::add:
      e_.alu(alu_op::add, flags::any, loop_work_2, work_3, by);
      return loop_work_2;
    case ir::atomic_op::and_:
      e_.alu(alu_op::and_, flags::any, loop_work_2, work_3, by);
      return loop_work_2;
    case ir::atomic_op::or_:
      e_.alu(alu_op::orr, flags::any, loop_work_2, work_3, by);
      return loop_work_2;
    case ir::atomic_op::xor_:
      e_.alu(alu_op::eor, flags::any, loop_work_2, work_3, by);
      return loop_work_2;
    default:
      break;
    }
    const bool is_signed = op == ir::atomic_op::smin || op == ir::atomic_op::smax;
    const cond changes = op == ir::atomic_op::umin   ? cond::above
                         : op == ir::atomic_op::umax ? cond::below
                         : op == ir::atomic_op::smin ? cond::greater
                                                     : cond::less;
    if (is_signed) {
      extend_sign(in.of, loop_work_2, work_3);
    } else {
      e_.move(loop_work_2, work_3);
    }
    e_.compare(loop_work_2, by);
    e_.if_then(changes);
    e_.move(loop_work_2, by);
    return loop_work_2;
  }

  void atomic_exchange(const ir::instruction &in) noexcept {
    const access how = access_of(in.of);
    const reg at = atomic_place(in);
    const reg expected = in_some_register(operand(in, 2), work_2);
    const reg wanted = in_some_register(operand(in, 3), loop_work_2);
    barrier_if(ir::releases(ir::order_of(in)));
    const label again = e_.new_label();
    const label done = e_.new_label();
    e_.bind(again);
    e_.load_exclusive(how, work_3, at);
    e_.compare(work_3, expected);
    e_.jump_if(cond::not_equal, done);
    e_.store_exclusive(how, loop_work, wanted, at);
    e_.compare(loop_work, 0U);
    e_.jump_if(cond::not_equal, again);
    e_.bind(done); // the condition is `equal` if it was stored
    barrier_if(ir::acquires(ir::order_of(in)));
    copy_result(in, 0, work_3);
    set_flag(in, cond::equal);
  }

  // --- What generator_base asks for ---

  void jump_if(cond c, label l) noexcept { e_.jump_if(c, l); }

  // --- Many ways: see `switching.hpp` ---

  [[nodiscard]] reg switched(const ir::instruction &in) noexcept { return in_some_register(operand(in, 0), work); }
  void jump_if_equal(reg r, type, std::uint64_t n, label l) noexcept {
    compare_with(r, number(static_cast<std::uint32_t>(n)), work_2);
    e_.jump_if(cond::equal, l);
  }
  void jump_if_below(reg r, type, std::uint64_t n, label l) noexcept {
    compare_with(r, number(static_cast<std::uint32_t>(n)), work_2);
    e_.jump_if(cond::below, l);
  }
  void jump_into(reg r, type, const jump_table &table, label otherwise) noexcept {
    const auto first = static_cast<std::uint32_t>(table.first);
    reg index = r;
    if (first != 0U) {
      if (arch::thumb::can_add(first)) {
        e_.alu(alu_op::sub, flags::any, work_3, r, first);
      } else {
        const reg by = in_some_register(number(first), work_2);
        e_.alu(alu_op::sub, flags::any, work_3, r, by);
      }
      index = work_3;
    }
    if (!table.complete) {
      e_.compare(index, table.entries - 1U);
      e_.jump_if(cond::above, otherwise);
    }
    // The table is after three instructions of 10 bytes; the lowest bit says that it is Thumb code.
    e_.address_after(work_2, 10U + 1U);
    e_.alu(alu_op::add, flags::any, work_2, work_2, shifted{index, shift_op::lsl, 2});
    e_.jump(work_2);
  }
  void table_entry(label l) noexcept { e_.jump_long(l); }
  void note_site(std::uint32_t which) noexcept {
    e_.move_immediate(work, which, flags::any);
    e_.store(access::w32, work, reg::sp, site_number());
  }
  void jump_unless_site(std::uint32_t which, label l) noexcept {
    e_.load(access::w32, work, reg::sp, site_number());
    compare_with(work, number(which), work_2);
    e_.jump_if(cond::not_equal, l);
  }

  // --- Calls ---

  /** @brief Moves the arguments of a call to where @p callee takes them; @p in_place are its words on the stack.
   * Returns the register with the address of an indirect call. */
  [[nodiscard]] reg pass_to(const ir::instruction &in, ir::symbol callee, bool in_place) noexcept {
    const std::uint32_t count = place_arguments(callee);
    for (std::uint32_t i = 0; i < ir::argument_count(in) && !failed_; ++i) {
      const std::uint32_t at = words_[i];
      const place to = at < passed_in_registers ? in_register(static_cast<reg>(at))
                       : in_place               ? incoming(at - passed_in_registers)
                                                : on_stack(bytes(at - passed_in_registers));
      add_move(to, operand(in, i + std::size_t{1}));
    }
    if (!ir::is_indirect(in.op)) {
      do_moves();
      return work;
    }
    const bool is_free = count < passed_in_registers; // the last of the registers for arguments; no move changes it
    add_move(is_free ? in_register(work_3) : call_address(), operand(in, in.operand_count - std::size_t{1}));
    do_moves();
    if (is_free) {
      return work_3;
    }
    copy(work, call_address());
    return work;
  }

  /** @brief The address of @p callee, an external or a link, to `work`. */
  void load_target(ir::symbol callee) noexcept {
    const literal l{e_.new_label(), callee};
    const auto added = literals_.try_push_back(l);
    check(added);
    if (literals_.size() == 1U) {
      first_literal_ = e_.size();
    }
    e_.load_word(work, l.at);
    if (m_.symbols()[callee.index].kind == ir::symbol_kind::link) {
      e_.load(access::w32, work, work, 0);
    }
  }

  /** @brief The results are in r0 to r3 after it, or else in memory from the returned word of the frame on. */
  [[nodiscard]] std::uint32_t call_with(const ir::instruction &in, ir::symbol callee) noexcept {
    const std::uint32_t words = place_arguments(callee);
    const std::uint32_t area = words_on_stack(words) + words_on_stack(words) % 2U;
    const reg address = pass_to(in, callee, false);
    if (returns_struct(callee)) {
      e_.alu(alu_op::add, flags::any, reg::r0, reg::sp, static_cast<std::uint32_t>(bytes(area)));
    }
    if (ir::is_indirect(in.op)) {
      e_.call(address);
    } else if (!ir::has_body(m_.symbols()[callee.index].kind)) {
      load_target(callee);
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
    const reg address = pass_to(in, callee, true);
    epilogue(reg::lr);
    if (ir::is_indirect(in.op)) {
      e_.jump(address);
    } else if (m_.symbols()[callee.index].kind == ir::symbol_kind::link) {
      load_target(callee);
      e_.jump(work);
    } else {
      e_.jump(functions_[callee.index]);
    }
  }
  void ret(const ir::instruction &in) noexcept {
    const std::uint32_t words = place_results(f_.self());
    if (returns_struct(f_.self())) {
      copy(work_2, result_address());
      for (std::uint32_t i = 0; i < in.operand_count && !failed_; ++i) {
        between_instructions();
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

  void finish() noexcept { put_literals(); }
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
  void after_jump() noexcept {
    if (!literals_.empty() && e_.size() - first_literal_ > 1024U) {
      put_literals();
    }
  }
  /** @brief The same in the middle of a block, or of many moves. Leaves the flags alone. */
  void between_instructions() noexcept {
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
    case opcode::ptrtoint:
    case opcode::inttoptr:
      return convert(in);
    case opcode::stack_slot:
      return stack_slot(in);
    case opcode::ptradd:
    case opcode::ptradd_s:
      return pointer(in);
    case opcode::atomic_load:
    case opcode::atomic_store:
    case opcode::atomic_rmw:
    case opcode::atomic_cmpxchg:
      return atomic(in);
    case opcode::fence:
      return fence(ir::order_of(in));
    case opcode::load:
    case opcode::store:
      return memory_access(in);
    case opcode::detour:
      return detour(in);
    case opcode::call:
    case opcode::call_indirect:
      return call(in);
    case opcode::guard:
      return guard(in);
    case opcode::source:
      return position(word(in, 0));
    case opcode::br:
      return go_to(in, 0);
    case opcode::br_if:
      return branch(in);
    case opcode::switch_:
      return many_ways(in);
    case opcode::ret:
      return ret(in);
    case opcode::tail_call:
    case opcode::tail_call_indirect:
      return tail_call(in);
    case opcode::resume:
      return resume(in);
    case opcode::trap:
      return e_.trap();
    }
  }

  const ir::module &before_; ///< With `i64`.
  reloco::span<const label> functions_;
  thumb_options options_;
  reloco::vector<literal> literals_;    ///< Those that are not in the code yet.
  reloco::vector<std::uint32_t> words_; ///< See `place_arguments` and `place_results`.
  std::size_t first_literal_ = 0;       ///< Where the first of `literals_` is loaded.
  std::size_t pushed_ = 0;              ///< In words.
  reg_list kept_{};
  std::int32_t frame_ = 0;  ///< Bytes below the saved registers.
  cond flag_ = cond::equal; ///< What holds if the value that is in the flags is true.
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
  const ir::module &words = lowered.value();
  return detail::try_generate_module<detail::t32::machine>(
      words, alloc, arch::arch_id::thumb, 4, arch::thumb::encoder(alloc),
      [&](arch::thumb::encoder &e, const ir::function &f, reloco::span<const arch::thumb::label> functions,
          machine_code &out) noexcept {
        detail::t32::function_generator one(e, m, words, f, functions, options, out, alloc);
        return one.try_generate();
      });
}
