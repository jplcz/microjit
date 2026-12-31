// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file aarch64.ipp
 * @brief Out-of-line bodies for `aarch64.hpp`, which includes this inside `namespace microjit::codegen`.
 */

namespace detail::a64 {

using arch::aarch64::access;
using arch::aarch64::bit_op;
using arch::aarch64::can_add;
using arch::aarch64::cond;
using arch::aarch64::encoder;
using arch::aarch64::label;
using arch::aarch64::logic_op;
using arch::aarch64::part;
using arch::aarch64::reg;
using arch::aarch64::select_op;
using arch::aarch64::shift_op;
using arch::aarch64::shifted;
using arch::aarch64::sum_op;
using arch::aarch64::width;
using ir::opcode;
using ir::type;

// These are never the home of a value: every instruction may use them. Moves only use the first two.
inline constexpr reg work = reg::x16;
inline constexpr reg work_2 = reg::x17;
inline constexpr reg work_3 = reg::x15;

// In a function with loops for atomic accesses, these are not either. Nothing else uses them.
inline constexpr reg loop_work = reg::x14;
inline constexpr reg loop_work_2 = reg::x13;

inline constexpr std::uint32_t passed_in_registers = 8;
inline constexpr reloco::array<std::uint8_t, passed_in_registers> argument_numbers{{0, 1, 2, 3, 4, 5, 6, 7}};
inline constexpr register_file homes{0x00007FFFU, 0x1FF80000U, argument_numbers}; ///< x0 to x14, and x19 to x28.

[[nodiscard]] constexpr selection_rules what_instructions_do() noexcept {
  selection_rules rules;
  rules.free_zext = true;
  rules.indexed_access = true;
  rules.most_shift = 3;
  rules.most_sum_shift = 31;
  rules.compare_and_use = true;
  rules.keep_in_flags = true;
  return rules;
}

/** @brief How many bits of a value count. The others are 0. */
[[nodiscard]] constexpr unsigned bits_of(type t) noexcept {
  return ir::is_integer(t) ? ir::integer_bits(t) : t == type::f32 ? 32U : 64U;
}
/** @brief The size to compute with. */
[[nodiscard]] constexpr width width_of(type t) noexcept { return bits_of(t) == 64U ? width::w64 : width::w32; }

[[nodiscard]] constexpr access access_of(type t) noexcept {
  switch (bits_of(t)) {
  case 1:
  case 8:
    return access::u8;
  case 16:
    return access::u16;
  case 32:
    return access::w32;
  default:
    return access::w64;
  }
}

/** @brief Something to test: the flags, or whether a register is 0. */
struct truth {
  enum class kind : std::uint8_t { flags, zero, not_zero };
  kind what = kind::flags;
  cond c = cond::equal;
  reg r = reg::zr;
  width w = width::w32;
};

/** @brief See `generator.hpp`. */
struct machine {
  using encoder = a64::encoder;
  using reg = a64::reg;
  using label = a64::label;
  using truth = a64::truth;
  using word = std::uint64_t;
  static constexpr reg work_2 = a64::work_2;
  static constexpr register_file homes = a64::homes;
  [[nodiscard]] static constexpr truth negate(truth t) noexcept {
    if (t.what == truth::kind::flags) {
      t.c = arch::aarch64::negate(t.c);
    } else {
      t.what = t.what == truth::kind::zero ? truth::kind::not_zero : truth::kind::zero;
    }
    return t;
  }
  [[nodiscard]] static constexpr std::uint64_t held(type, std::uint64_t bits) noexcept { return bits; }
};

/** @brief The address of an external, in the code. */
struct literal {
  label at{};
  ir::symbol to{};
};

/** @brief Generates the code of one function. */
class RELOCO_OWNER function_generator : public generator_base<function_generator, machine> {
public:
  function_generator(encoder &e RELOCO_LIFETIMEBOUND, const ir::module &m RELOCO_LIFETIMEBOUND,
                     const ir::function &f RELOCO_LIFETIMEBOUND,
                     reloco::span<const label> functions RELOCO_LIFETIMEBOUND, const aarch64_options &options,
                     machine_code &out RELOCO_LIFETIMEBOUND, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : generator_base(e, m, f, out, alloc), functions_(functions), options_(options), literals_(alloc) {}

private:
  friend generator_base;
  friend switch_writer<function_generator, label>;

  [[nodiscard]] static constexpr selection_rules rules() noexcept { return what_instructions_do(); }

  // --- The frame. Above it are the registers that were pushed ---

  [[nodiscard]] static constexpr std::uint32_t words_on_stack(std::uint32_t count) noexcept {
    return count > passed_in_registers ? count - passed_in_registers : 0U;
  }
  /** @brief The argument @p i that this function was given. */
  [[nodiscard]] place given(std::uint32_t i) const noexcept {
    return i < passed_in_registers ? in_register(static_cast<reg>(i))
                                   : on_stack(frame_ + bytes(pushed_ + (i - passed_in_registers)));
  }
  /** @brief Up to an even number, as sp is always a multiple of 16. */
  [[nodiscard]] static constexpr std::size_t even(std::size_t words) noexcept { return words + words % 2U; }

  void lay_out_frame() noexcept {
    std::uint32_t outgoing = 0;
    bool calls = false;
    for (const ir::instruction &in : f_.instructions()) {
      if (ir::is_call(in.op)) { // the arguments of a tail call go where those of this function are
        calls = true;
        const std::uint32_t needed = words_on_stack(ir::argument_count(in));
        outgoing = outgoing < needed ? needed : outgoing;
      }
    }
    if (calls) {
      push(reg::fp);
      push(reg::lr);
    }
    for (std::uint32_t left = homes_.used() & homes.kept; left != 0U; left &= left - 1U) {
      push(static_cast<reg>(reloco::trailing_zeros(left)));
    }
    if (pushed_ % 2U != 0U) {
      push(reg::zr);
    }
    const std::size_t size = even(arrange_stack(outgoing, 0));
    const std::size_t given_there = words_on_stack(f_.blocks()[0].shape.parameter_count);
    // What is far above sp could not be reached.
    if (size > options_.most_frame / 8U || size + pushed_ + given_there > 4096U) {
      refuse("the function needs more stack than allowed");
      return;
    }
    frame_ = bytes(size);
  }
  void push(reg r) noexcept {
    saves_[pushed_] = r;
    ++pushed_;
  }

  void prologue() noexcept {
    for (std::size_t i = 0; i < pushed_; i += 2U) {
      if (i == 0U) {
        e_.push_pair(saves_[0], saves_[1], bytes(pushed_));
      } else {
        e_.store_pair(saves_[i], saves_[i + 1U], reg::sp, bytes(i));
      }
    }
    if (pushed_ > 0U && saves_[0] == reg::fp) {
      e_.sum(sum_op::add, width::w64, reg::fp, reg::sp, std::uint64_t{0});
    }
    move_stack(sum_op::sub);
    const ir::block_info entry = f_.blocks()[0];
    const bool host = m_.symbols()[f_.self().index].kind == ir::symbol_kind::host;
    for (std::uint32_t i = 0; i < entry.shape.parameter_count && !failed_; ++i) {
      const std::uint32_t v = entry.first_parameter + i;
      if (host) {
        clear_above(f_.values()[v].of, given(i));
      }
      add_move(home(v), given(i));
    }
    do_moves();
  }
  void move_stack(sum_op op) noexcept {
    const auto n = static_cast<std::uint64_t>(frame_);
    if (n == 0U) {
      return;
    }
    if (can_add(width::w64, n)) {
      e_.sum(op, width::w64, reg::sp, reg::sp, n);
    } else {
      e_.move_immediate(work, n);
      e_.sum(op, width::w64, reg::sp, reg::sp, work, part::u64, 0);
    }
  }
  /** @brief C++ may leave something else above a value of fewer than 64 bits. Changes the first register to work with.
   */
  void clear_above(type t, const place &p) noexcept {
    if (bits_of(t) == 64U) {
      return;
    }
    if (p.where == place::kind::reg) {
      cut(t, p.in, p.in);
      return;
    }
    // The words belong to the function that is called.
    e_.load(access_of(t), work, reg::sp, p.offset);
    e_.store(access::w64, work, reg::sp, p.offset);
  }
  void epilogue() noexcept {
    move_stack(sum_op::add);
    for (std::size_t i = pushed_; i > 0U; i -= 2U) {
      if (i == 2U) {
        e_.pop_pair(saves_[0], saves_[1], bytes(pushed_));
      } else {
        e_.load_pair(saves_[i - 2U], saves_[i - 1U], reg::sp, bytes(i - 2U));
      }
    }
  }

  // --- Values. No moves, and nothing here, change the flags ---

  void copy(reg to, const place &from) noexcept {
    if (from.is_constant()) {
      e_.move_immediate(to, from.bits);
    } else if (from.where == place::kind::stack) {
      e_.load(access::w64, to, reg::sp, from.offset);
    } else if (from.in != to) {
      e_.move(width::w64, to, from.in);
    }
  }
  /** @brief May change `work` if @p from is not a register. */
  void copy(const place &to, const place &from) noexcept {
    if (to.where == place::kind::reg) {
      copy(to.in, from);
      return;
    }
    const reg r = or_zero(from, work);
    e_.store(access::w64, r, reg::sp, to.offset);
  }
  /** @brief A register that holds the value: its home, or else @p other, into which it is loaded. */
  [[nodiscard]] reg in_some_register(const place &p, reg other) noexcept {
    if (p.where == place::kind::reg) {
      return p.in;
    }
    copy(other, p);
    return other;
  }
  /** @brief The same, but for 0 it is `zr`, which some instructions take for sp: only for those that do not. */
  [[nodiscard]] reg or_zero(const place &p, reg other) noexcept {
    return p.is_constant() && p.bits == 0U ? reg::zr : in_some_register(p, other);
  }
  /** @brief A register to compute @p to in, which may be that of an operand: for the last instruction. */
  [[nodiscard]] static reg last_register(const place &to) noexcept {
    return to.where == place::kind::reg ? to.in : work;
  }

  /** @brief Only the bits of @p t of @p from, whatever is above. */
  void cut(type t, reg to, reg from) noexcept {
    const unsigned bits = bits_of(t);
    if (bits < 32U) {
      e_.extract(false, width::w32, to, from, 0, bits);
    } else if (bits == 32U || to != from) {
      e_.move(width_of(t), to, from);
    }
  }
  /** @brief What is left to do after an operation in the size of @p t: nothing for 32 and 64 bits. */
  void tidy(type t, reg r) noexcept {
    if (bits_of(t) < 32U) {
      cut(t, r, r);
    }
  }
  /** @brief The operand as a signed number of 32 or 64 bits, in some register. */
  [[nodiscard]] reg with_sign(type t, const place &p, reg other) noexcept {
    if (bits_of(t) >= 32U) {
      return in_some_register(p, other);
    }
    if (p.is_constant()) {
      e_.move_immediate(other, ir::eval_sext(t, type::i32, p.bits));
    } else {
      const reg r = in_some_register(p, other);
      e_.extract(true, width::w32, other, r, 0, bits_of(t));
    }
    return other;
  }
  [[nodiscard]] reg with_sign_if(bool is_signed, type t, const place &p, reg other) noexcept {
    return is_signed ? with_sign(t, p, other) : in_some_register(p, other);
  }

  // --- Integers ---

  /** @brief `op to, a, b`, with @p other for a constant that needs a register. */
  void sum(sum_op op, width w, reg to, reg a, const place &b, reg other) noexcept {
    if (b.is_constant() && can_add(w, b.bits)) {
      e_.sum(op, w, to, a, b.bits);
      return;
    }
    const reg r = in_some_register(b, other);
    e_.sum(op, w, to, a, r);
  }
  void logic(logic_op op, width w, reg to, reg a, const place &b, reg other) noexcept {
    if (b.is_constant() && arch::aarch64::logic_immediate(w, b.bits)) {
      e_.logic(op, w, to, a, b.bits);
      return;
    }
    const reg r = or_zero(b, other);
    e_.logic(op, w, to, a, r);
  }

  void integer(const ir::instruction &in) noexcept {
    switch (static_cast<ir::int_op>(in.sub)) {
    case ir::int_op::add:
      return add_or_subtract(in, sum_op::add);
    case ir::int_op::sub:
      return add_or_subtract(in, sum_op::sub);
    case ir::int_op::and_:
      return bitwise(in, logic_op::and_);
    case ir::int_op::or_:
      return bitwise(in, logic_op::orr);
    case ir::int_op::xor_:
      return bitwise(in, logic_op::eor);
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

  void add_or_subtract(const ir::instruction &in, sum_op op) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    const width w = width_of(in.of);
    for (const std::size_t i : {std::size_t{1}, std::size_t{0}}) {
      if (op == sum_op::add && takes(in, i, opcode::integer)) {
        const reg a = or_zero(operand(in, 1U - i), work);
        const shifted b = shifted_operand(word(in, i), work_2);
        e_.sum(op, w, x, a, b);
        copy(to, in_register(x));
        return;
      }
    }
    place a = operand(in, 0);
    place b = operand(in, 1);
    if (a.is_constant() && op == sum_op::add) {
      std::swap(a, b);
    }
    if (a.is_constant()) {
      const reg r = or_zero(a, work);
      const reg s = in_some_register(b, work_2);
      e_.sum(op, w, x, r, s);
    } else {
      const reg r = in_some_register(a, work);
      sum(op, w, x, r, b, work_2);
    }
    tidy(in.of, x);
    copy(to, in_register(x));
  }

  void bitwise(const ir::instruction &in, logic_op op) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    place a = operand(in, 0);
    place b = operand(in, 1);
    if (a.is_constant()) {
      std::swap(a, b);
    }
    const reg r = in_some_register(a, work);
    logic(op, width_of(in.of), x, r, b, work_2);
    copy(to, in_register(x));
  }

  void product(const ir::instruction &in) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    const reg a = in_some_register(operand(in, 0), work);
    const reg b = in_some_register(operand(in, 1), work_2);
    e_.multiply(width_of(in.of), x, a, b);
    tidy(in.of, x);
    copy(to, in_register(x));
  }

  void upper_product(const ir::instruction &in, bool is_signed) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    const reg a = with_sign_if(is_signed, in.of, operand(in, 0), work);
    const reg b = with_sign_if(is_signed, in.of, operand(in, 1), work_2);
    const unsigned bits = bits_of(in.of);
    if (bits == 64U) {
      e_.multiply_high(is_signed, x, a, b);
    } else if (bits == 32U) {
      e_.multiply_long(is_signed, x, a, b);
      e_.shift(shift_op::lsr, width::w64, x, x, 32);
    } else {
      e_.multiply(width::w32, x, a, b);
      e_.extract(false, width::w32, x, x, bits, bits);
    }
    copy(to, in_register(x));
  }

  /** @brief The CPU gives 0 for a division by 0, which is right for the rest: nothing is subtracted. */
  void division(const ir::instruction &in, bool is_signed, bool rest) noexcept {
    const place to = result(in);
    const place by = operand(in, 1);
    const width w = width_of(in.of);
    const reg a = with_sign_if(is_signed, in.of, operand(in, 0), work);
    const reg b = with_sign_if(is_signed, in.of, by, work_2);
    e_.divide(is_signed, w, work_3, a, b);
    if (rest) {
      e_.multiply_subtract(w, work_3, work_3, b, a);
    } else if (!by.is_constant() || by.bits == 0U) {
      e_.compare(w, b, std::uint64_t{0});
      e_.select(select_op::invert, w, work_3, work_3, reg::zr, cond::not_equal);
    }
    tidy(in.of, work_3);
    copy(to, in_register(work_3));
  }

  void shift(const ir::instruction &in, shift_op op) noexcept {
    const place to = result(in);
    const place by = operand(in, 1);
    const unsigned bits = bits_of(in.of);
    if (bits == 1U) {
      copy(to, operand(in, 0)); // by 0
      return;
    }
    const width w = width_of(in.of);
    const reg x = last_register(to);
    const reg a = with_sign_if(op == shift_op::asr, in.of, operand(in, 0), work);
    if (by.is_constant()) {
      e_.shift(op, w, x, a, static_cast<unsigned>(by.bits % bits));
    } else {
      reg n = in_some_register(by, work_2);
      if (bits < 32U) { // the CPU takes the amount modulo 32 or 64
        e_.logic(logic_op::and_, width::w32, work_2, n, std::uint64_t{bits} - 1U);
        n = work_2;
      }
      e_.shift(op, w, x, a, n);
    }
    if (op != shift_op::lsr) {
      tidy(in.of, x);
    }
    copy(to, in_register(x));
  }

  void rotate(const ir::instruction &in, bool left) noexcept {
    const place to = result(in);
    const place by = operand(in, 1);
    const unsigned bits = bits_of(in.of);
    if (bits == 1U) {
      copy(to, operand(in, 0));
      return;
    }
    const width w = width_of(in.of);
    const reg x = last_register(to);
    reg n = work_2;
    if (!by.is_constant()) {
      n = in_some_register(by, work_2);
      if (left) {
        e_.sum(sum_op::sub, width::w32, work_2, reg::zr, n);
        n = work_2;
      }
    }
    reg a = in_some_register(operand(in, 0), work);
    // With copies above, turning all 32 bits turns each of them.
    for (unsigned have = bits; have < 32U; have *= 2U) {
      e_.logic(logic_op::orr, w, work, a, shifted{a, shift_op::lsl, static_cast<std::uint8_t>(have)});
      a = work;
    }
    if (by.is_constant()) {
      e_.shift(shift_op::ror, w, x, a, static_cast<unsigned>((left ? 0U - by.bits : by.bits) % bits));
    } else {
      e_.shift(shift_op::ror, w, x, a, n);
    }
    tidy(in.of, x);
    copy(to, in_register(x));
  }

  /** @brief The first operand if @p first holds between the two, or else the second. */
  void choice(const ir::instruction &in, cond first, bool is_signed) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    const width w = width_of(in.of);
    const reg a = with_sign_if(is_signed, in.of, operand(in, 0), work);
    const reg b = with_sign_if(is_signed, in.of, operand(in, 1), work_2);
    e_.compare(w, a, b);
    e_.select(select_op::select, w, x, a, b, first);
    if (is_signed) {
      tidy(in.of, x);
    }
    copy(to, in_register(x));
  }

  void unary(const ir::instruction &in) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    const unsigned bits = bits_of(in.of);
    const width w = width_of(in.of);
    const reg a = in_some_register(operand(in, 0), work);
    switch (static_cast<ir::int_unary_op>(in.sub)) {
    case ir::int_unary_op::neg:
      e_.sum(sum_op::sub, w, x, reg::zr, a);
      tidy(in.of, x);
      break;
    case ir::int_unary_op::not_:
      e_.logic(logic_op::orn, w, x, reg::zr, a);
      tidy(in.of, x);
      break;
    case ir::int_unary_op::clz:
      e_.bits(bit_op::clz, w, x, a);
      if (bits < 32U) {
        e_.sum(sum_op::sub, w, x, x, std::uint64_t{32} - bits);
      }
      break;
    case ir::int_unary_op::ctz:
      if (bits < 32U) {
        e_.logic(logic_op::orr, w, work, a, std::uint64_t{1} << bits);
        e_.bits(bit_op::rbit, w, x, work);
      } else {
        e_.bits(bit_op::rbit, w, x, a);
      }
      e_.bits(bit_op::clz, w, x, x);
      break;
    case ir::int_unary_op::popcnt:
      count_bits(x, a, bits);
      break;
    case ir::int_unary_op::bswap:
      e_.bits(bits == 16U ? bit_op::rev16 : bit_op::rev, w, x, a);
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
    const width w = bits == 64U ? width::w64 : width::w32;
    const std::uint64_t all = bits == 64U ? ~std::uint64_t{0} : 0xFFFFFFFFU;
    e_.logic(logic_op::and_, w, work_2, from, all / 3U * 2U);
    e_.sum(sum_op::sub, w, work, from, shifted{work_2, shift_op::lsr, 1});
    e_.logic(logic_op::and_, w, work_2, work, all / 5U * 4U);
    e_.logic(logic_op::and_, w, work, work, all / 5U);
    e_.sum(sum_op::add, w, work, work, shifted{work_2, shift_op::lsr, 2});
    e_.sum(sum_op::add, w, work, work, shifted{work, shift_op::lsr, 4});
    e_.logic(logic_op::and_, w, work, work, all / 17U);
    e_.move_immediate(work_2, all / 255U);
    e_.multiply(w, work, work, work_2);
    e_.shift(shift_op::lsr, w, to, work, bits == 64U ? 56U : 24U);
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
    e_.set_if(x, c);
    copy(to, in_register(x));
  }

  void overflow(const ir::instruction &in) noexcept {
    const auto op = static_cast<ir::overflow_op>(in.sub);
    const bool is_signed = op != ir::overflow_op::umul;
    const bool sums = op == ir::overflow_op::sadd || op == ir::overflow_op::ssub;
    const unsigned bits = bits_of(in.of);
    const width w = width_of(in.of);
    const place second = operand(in, 1);
    const reg a = with_sign_if(is_signed, in.of, operand(in, 0), work);
    if (bits >= 32U && sums) {
      const place to = result(in);
      const reg x = last_register(to);
      sum(op == ir::overflow_op::sadd ? sum_op::adds : sum_op::subs, w, x, a, second, work_2);
      copy(to, in_register(x));
      set_flag(in, cond::overflow);
      return;
    }
    const reg b = with_sign_if(is_signed, in.of, second, work_2);
    // The exact result is compared with what is left of it.
    if (bits == 64U) {
      e_.multiply(w, work_3, a, b);
      e_.multiply_high(is_signed, work, a, b);
      e_.compare(w, work, is_signed ? shifted{work_3, shift_op::asr, 63} : shifted{reg::zr});
    } else if (bits == 32U) {
      e_.multiply_long(is_signed, work_3, a, b);
      e_.sum(sum_op::subs, width::w64, reg::zr, work_3, work_3, is_signed ? part::s32 : part::u32, 0);
    } else {
      if (sums) {
        e_.sum(op == ir::overflow_op::sadd ? sum_op::add : sum_op::sub, w, work_3, a, b);
      } else {
        e_.multiply(w, work_3, a, b);
      }
      e_.extract(is_signed, w, work, work_3, 0, bits);
      e_.compare(w, work, work_3);
    }
    cut(in.of, work_3, work_3);
    copy(result(in), in_register(work_3));
    set_flag(in, cond::not_equal);
  }

  void with_carry(const ir::instruction &in, bool subtracts) noexcept {
    if (bits_of(in.of) < 32U) {
      short_with_carry(in, subtracts);
      return;
    }
    const width w = width_of(in.of);
    const std::uint32_t carry = word(in, 2);
    const bool continues = chosen_.in_flags(carry);
    const place from = continues ? place{} : home(carry);
    const bool starts = !continues && from.is_constant() && from.bits == 0U;
    if (!continues && !starts) {
      const reg c = in_some_register(from, work);
      // The CPU's carry is the opposite of a borrow.
      if (subtracts) {
        e_.compare(width::w32, reg::zr, c);
      } else {
        e_.compare(width::w32, c, std::uint64_t{1});
      }
    }
    const cond gives = subtracts ? cond::below : cond::above_equal;
    const place b = operand(in, 1);
    const reg x = in_some_register(operand(in, 0), work);
    if (chosen_.uses(in.first_result) == 0U && subtracts && starts) {
      sum(sum_op::subs, w, reg::zr, x, b, work_2);
      set_flag(in, gives);
      return;
    }
    const place to = result(in);
    const reg to_x = last_register(to);
    const sum_op op = subtracts ? sum_op::subs : sum_op::adds;
    if (starts) {
      sum(op, w, to_x, x, b, work_2);
    } else {
      const reg y = or_zero(b, work_2);
      e_.sum_with_carry(op, w, to_x, x, y);
    }
    copy(to, in_register(to_x));
    set_flag(in, gives);
  }

  /** @brief With room above for the carry. */
  void short_with_carry(const ir::instruction &in, bool subtracts) noexcept {
    const unsigned bits = bits_of(in.of);
    const sum_op op = subtracts ? sum_op::sub : sum_op::add;
    const reg a = in_some_register(operand(in, 0), work);
    sum(op, width::w32, work_3, a, operand(in, 1), work_2);
    sum(op, width::w32, work_3, work_3, operand(in, 2), work_2);
    if (chosen_.uses(in.first_result + 1U) != 0U) {
      e_.extract(false, width::w32, work, work_3, bits, 1); // for a difference, a part of the sign
      copy(result(in, 1), in_register(work));
    }
    e_.extract(false, width::w32, work, work_3, 0, bits);
    copy(result(in), in_register(work));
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

  /** @brief What is returned holds if the `icmp` does. */
  [[nodiscard]] truth compare(const ir::instruction &in) noexcept {
    const auto c = static_cast<ir::int_cond>(in.sub);
    const width w = width_of(in.of);
    const place a = operand(in, 0);
    const place b = operand(in, 1);
    const bool is_signed = c >= ir::int_cond::slt;
    const reg x = with_sign_if(is_signed, in.of, a, work);
    if (b.is_constant() && b.bits == 0U && (c == ir::int_cond::eq || c == ir::int_cond::ne)) {
      return truth{c == ir::int_cond::eq ? truth::kind::zero : truth::kind::not_zero, cond::equal, x, w};
    }
    if (is_signed && bits_of(in.of) < 32U && b.is_constant()) {
      sum(sum_op::subs, w, reg::zr, x, number(ir::eval_sext(in.of, type::i32, b.bits)), work_2);
    } else if (is_signed) {
      if (b.is_constant()) {
        sum(sum_op::subs, w, reg::zr, x, b, work_2);
      } else {
        const reg y = with_sign(in.of, b, work_2);
        e_.compare(w, x, y);
      }
    } else {
      sum(sum_op::subs, w, reg::zr, x, b, work_2);
    }
    return truth{truth::kind::flags, condition_of(c), reg::zr, w};
  }

  /** @brief Tests the `i1` @p v; what is returned holds if it is true. May change all registers to work with. */
  [[nodiscard]] truth condition(std::uint32_t v) noexcept {
    if (const reloco::optional<ir::instruction> by = chosen_.absorbed(f_, v)) {
      if (by.value().op == opcode::icmp) {
        return compare(by.value());
      }
      if (by.value().op == opcode::integer) { // the opposite of something
        const std::uint32_t inner = word(by.value(), 0);
        const reloco::optional<ir::instruction> compares = chosen_.absorbed(f_, inner);
        const truth t = compares && compares.value().op == opcode::icmp ? compare(compares.value()) : tested(inner);
        return machine::negate(t);
      }
    }
    return tested(v);
  }
  [[nodiscard]] truth tested(std::uint32_t v) noexcept {
    if (chosen_.in_flags(v)) {
      return truth{truth::kind::flags, flag_, reg::zr, width::w32};
    }
    const reg r = in_some_register(home(v), work);
    return truth{truth::kind::not_zero, cond::equal, r, width::w32};
  }
  /** @brief The same as a condition of the flags. */
  [[nodiscard]] cond in_the_flags(truth t) noexcept {
    if (t.what == truth::kind::flags) {
      return t.c;
    }
    e_.compare(t.w, t.r, std::uint64_t{0});
    return t.what == truth::kind::zero ? cond::equal : cond::not_equal;
  }

  void comparison(const ir::instruction &in) noexcept {
    const truth t = compare(in);
    const cond c = in_the_flags(t);
    const place to = result(in);
    const reg x = last_register(to);
    e_.set_if(x, c);
    copy(to, in_register(x));
  }

  /** @brief The flags stay as they are, for the next one. */
  void select(const ir::instruction &in) noexcept {
    const truth t = condition(word(in, 0));
    cond c = in_the_flags(t);
    const width w = width_of(in.of);
    const std::uint64_t ones = w == width::w64 ? ~std::uint64_t{0} : 0xFFFFFFFFU;
    const place to = result(in);
    const reg x = last_register(to);
    place a = operand(in, 1);
    place b = operand(in, 2);
    const auto from_zero = [ones](const place &p) { return p.is_constant() && (p.bits == 1U || p.bits == ones); };
    if (from_zero(a) && !from_zero(b)) {
      std::swap(a, b);
      c = arch::aarch64::negate(c);
    }
    select_op op = select_op::select;
    if (from_zero(b)) { // 0 + 1, or ~0
      op = b.bits == 1U ? select_op::increment : select_op::invert;
      b = number(0);
    }
    const reg r = or_zero(a, work);
    const reg s = or_zero(b, work_2);
    e_.select(op, w, x, r, s, c);
    copy(to, in_register(x));
  }

  // --- Conversions and addresses ---

  void convert(const ir::instruction &in) noexcept {
    const type from = f_.values()[word(in, 0)].of;
    const place to = result(in);
    const reg x = last_register(to);
    const reg a = in_some_register(operand(in, 0), work);
    if (in.op == opcode::sext) {
      e_.extract(true, width_of(in.of), x, a, 0, bits_of(from));
      tidy(in.of, x);
    } else {
      cut(in.op == opcode::trunc || in.op == opcode::ptrtoint ? in.of : from, x, a);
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
    const std::uint32_t at = take_area();
    if (can_add(width::w64, at)) {
      e_.sum(sum_op::add, width::w64, x, reg::sp, at);
    } else {
      e_.move_immediate(work, at);
      e_.sum(sum_op::add, width::w64, x, reg::sp, work, part::u64, 0);
    }
    copy(to, in_register(x));
  }

  void pointer(const ir::instruction &in) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    const reg base = in_some_register(operand(in, 0), work);
    if (takes(in, 1, opcode::integer)) {
      const shifted index = shifted_operand(word(in, 1), work_2);
      e_.sum(sum_op::add, width::w64, x, base, index);
      copy(to, in_register(x));
      return;
    }
    const place by = operand(in, 1);
    const bool is_signed = in.op == opcode::ptradd_s && bits_of(in.of) < 64U;
    if (is_signed && by.is_constant()) {
      sum(sum_op::add, width::w64, x, base, number(ir::eval_sext(in.of, type::i64, by.bits)), work_2);
    } else if (is_signed) {
      const reg index = in_some_register(by, work_2);
      e_.extract(true, width::w64, work_2, index, 0, bits_of(in.of));
      e_.sum(sum_op::add, width::w64, x, base, work_2);
    } else {
      sum(sum_op::add, width::w64, x, base, by, work_2);
    }
    copy(to, in_register(x));
  }

  // --- Memory ---

  void memory_access(const ir::instruction &in) noexcept {
    const bool stores = in.op == opcode::store;
    const std::size_t pointer_at = stores ? 3U : 2U;
    const bool has_slow = in.flags.contains(ir::attribute::has_slow);
    label back{};
    if (has_slow) {
      const truth fast = condition(word(in, pointer_at + 1U));
      back = detour_unless(fast, static_cast<std::uint32_t>(pointer_at + 2U));
    }
    const bool swaps = in.flags.contains(ir::attribute::big) && bits_of(in.of) > 8U;
    const bit_op swap = bits_of(in.of) == 16U ? bit_op::rev16 : bit_op::rev;
    const place to = stores ? place{} : result(in);
    reg x = last_register(to);
    if (stores) {
      x = or_zero(operand(in, 2), work_3);
      if (swaps) {
        e_.bits(swap, width_of(in.of), work_3, x);
        x = work_3;
      }
    }
    transfer(access_of(in.of), stores, x, word(in, pointer_at), static_cast<std::int32_t>(word(in, 1)));
    if (!stores) {
      if (swaps) {
        e_.bits(swap, width_of(in.of), x, x);
      }
      copy(to, in_register(x));
    }
    if (has_slow) {
      e_.bind(back);
    }
  }

  void transfer(access how, bool stores, reg x, std::uint32_t pointer, std::int64_t offset) noexcept {
    const reloco::optional<ir::instruction> absorbed = chosen_.absorbed(f_, pointer);
    reg base = in_some_register(home(absorbed ? word(absorbed.value(), 0) : pointer), work);
    if (absorbed) {
      const shifted index = shifted_operand(word(absorbed.value(), 1), work_2);
      const bool scaled = index.amount != 0U;
      if (!scaled || 1U << index.amount == arch::aarch64::size_of(how)) {
        if (stores) {
          e_.store(how, x, base, index.r, part::u64, scaled);
        } else {
          e_.load(how, x, base, index.r, part::u64, scaled);
        }
        return;
      }
      e_.sum(sum_op::add, width::w64, work, base, index);
      base = work;
    } else if (!arch::aarch64::reaches(how, offset)) {
      sum(sum_op::add, width::w64, work, base, number(static_cast<std::uint64_t>(offset)), work_2);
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
    return registers_without(taken, [&](const ir::instruction &in) {
      return in.op == opcode::atomic_cmpxchg || (in.op == opcode::atomic_rmw && !options_.lse);
    });
  }

  void atomic(const ir::instruction &in) noexcept {
    const std::uint32_t pointer_at = ir::pointer_operand(in.op);
    const bool has_slow = in.flags.contains(ir::attribute::has_slow);
    label back{};
    if (has_slow) {
      const truth fast = condition(word(in, pointer_at + 1U));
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

  void fence(ir::memory_order order) noexcept { e_.barrier(order == ir::memory_order::acquire); }

  /** @brief A register with the address of the memory. May change `work` and `work_2`. */
  [[nodiscard]] reg atomic_place(const ir::instruction &in) noexcept {
    const auto offset = static_cast<std::int32_t>(word(in, 1));
    const reg base = in_some_register(operand(in, ir::pointer_operand(in.op)), work);
    if (offset == 0) {
      return base;
    }
    sum(sum_op::add, width::w64, work, base, number(static_cast<std::uint64_t>(std::int64_t{offset})), work_2);
    return work;
  }
  void atomic_load(const ir::instruction &in) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    if (ir::acquires(ir::order_of(in))) {
      const reg from = atomic_place(in);
      e_.load_acquire(access_of(in.of), x, from);
    } else {
      transfer(access_of(in.of), false, x, word(in, 2), static_cast<std::int32_t>(word(in, 1)));
    }
    copy(to, in_register(x));
  }
  void atomic_store(const ir::instruction &in) noexcept {
    const reg x = or_zero(operand(in, 2), work_3);
    if (ir::releases(ir::order_of(in))) {
      const reg to = atomic_place(in);
      e_.store_release(access_of(in.of), x, to);
    } else {
      transfer(access_of(in.of), true, x, word(in, 3), static_cast<std::int32_t>(word(in, 1)));
    }
  }

  void atomic_change(const ir::instruction &in) noexcept {
    const ir::atomic_op op = ir::atomic_op_of(in);
    const ir::memory_order order = ir::order_of(in);
    const access how = access_of(in.of);
    const reg at = atomic_place(in);
    if (options_.lse) {
      reg by = or_zero(operand(in, 2), work_2);
      if (op == ir::atomic_op::and_) {
        e_.logic(logic_op::orn, width_of(in.of), work_2, reg::zr, by);
        by = work_2;
      }
      const place to = result(in);
      const reg x = last_register(to);
      e_.atomic(name_of(op), how, ir::acquires(order), ir::releases(order), by, x, at);
      copy(to, in_register(x));
      return;
    }
    const bool is_signed = op == ir::atomic_op::smin || op == ir::atomic_op::smax;
    const reg by = with_sign_if(is_signed, in.of, operand(in, 2), work_2);
    const label again = e_.new_label();
    e_.bind(again);
    e_.load_exclusive(how, ir::acquires(order), work_3, at);
    const reg changed = change(in, by);
    e_.store_exclusive(how, ir::releases(order), loop_work, changed, at);
    e_.jump_if_not_zero(width::w32, loop_work, again);
    copy(result(in), in_register(work_3));
  }
  /** @brief A register with what to store for `work_3`, which was loaded. */
  [[nodiscard]] reg change(const ir::instruction &in, reg by) noexcept {
    const width w = width_of(in.of);
    const ir::atomic_op op = ir::atomic_op_of(in);
    switch (op) {
    case ir::atomic_op::xchg:
      return by;
    case ir::atomic_op::add:
      e_.sum(sum_op::add, w, loop_work_2, work_3, by);
      return loop_work_2;
    case ir::atomic_op::and_:
      e_.logic(logic_op::and_, w, loop_work_2, work_3, by);
      return loop_work_2;
    case ir::atomic_op::or_:
      e_.logic(logic_op::orr, w, loop_work_2, work_3, by);
      return loop_work_2;
    case ir::atomic_op::xor_:
      e_.logic(logic_op::eor, w, loop_work_2, work_3, by);
      return loop_work_2;
    default:
      break;
    }
    const bool is_signed = op == ir::atomic_op::smin || op == ir::atomic_op::smax;
    reg old = work_3;
    if (is_signed && bits_of(in.of) < 32U) {
      e_.extract(true, width::w32, loop_work, old, 0, bits_of(in.of));
      old = loop_work;
    }
    const cond stays = op == ir::atomic_op::umin   ? cond::below_equal
                       : op == ir::atomic_op::umax ? cond::above_equal
                       : op == ir::atomic_op::smin ? cond::less_equal
                                                   : cond::greater_equal;
    e_.compare(w, old, by);
    e_.select(select_op::select, w, loop_work_2, old, by, stays);
    return loop_work_2;
  }
  [[nodiscard]] static constexpr arch::aarch64::atomic_op name_of(ir::atomic_op op) noexcept {
    using arch::aarch64::atomic_op;
    constexpr reloco::array<atomic_op, 9> names{{atomic_op::add, atomic_op::clear, atomic_op::set, atomic_op::eor,
                                                 atomic_op::swap, atomic_op::umin, atomic_op::umax, atomic_op::smin,
                                                 atomic_op::smax}};
    return names[static_cast<std::size_t>(op)];
  }

  void atomic_exchange(const ir::instruction &in) noexcept {
    const access how = access_of(in.of);
    const width w = width_of(in.of);
    const bool acquires = ir::acquires(ir::order_of(in));
    const bool releases = ir::releases(ir::order_of(in));
    const reg at = atomic_place(in);
    const reg expected = or_zero(operand(in, 2), work_2);
    const reg wanted = or_zero(operand(in, 3), loop_work_2);
    if (options_.lse) {
      e_.move(width::w64, work_3, expected);
      e_.compare_exchange(how, acquires, releases, work_3, wanted, at);
      e_.compare(w, work_3, expected);
    } else {
      const label again = e_.new_label();
      const label done = e_.new_label();
      e_.bind(again);
      e_.load_exclusive(how, acquires, work_3, at);
      e_.compare(w, work_3, expected);
      e_.jump_if(cond::not_equal, done);
      e_.store_exclusive(how, releases, loop_work, wanted, at);
      e_.jump_if_not_zero(width::w32, loop_work, again);
      e_.bind(done);
    }
    copy(result(in), in_register(work_3));
    set_flag(in, cond::equal);
  }

  // --- What generator_base asks for ---

  void jump_if(truth t, label l) noexcept {
    switch (t.what) {
    case truth::kind::flags:
      return e_.jump_if(t.c, l);
    case truth::kind::zero:
      return e_.jump_if_zero(t.w, t.r, l);
    case truth::kind::not_zero:
      return e_.jump_if_not_zero(t.w, t.r, l);
    }
  }
  void note_site(std::uint32_t which) noexcept {
    e_.move_immediate(work, which);
    e_.store(access::w64, work, reg::sp, site_number());
  }
  void jump_unless_site(std::uint32_t which, label l) noexcept {
    e_.load(access::w64, work, reg::sp, site_number());
    sum(sum_op::subs, width::w32, reg::zr, work, number(which), work_2);
    e_.jump_if(cond::not_equal, l);
  }

  // --- Many ways: see `switching.hpp` ---

  [[nodiscard]] reg switched(const ir::instruction &in) noexcept { return in_some_register(operand(in, 0), work); }
  void jump_if_equal(reg r, type t, std::uint64_t n, label l) noexcept {
    if (n == 0U) {
      e_.jump_if_zero(width_of(t), r, l);
      return;
    }
    sum(sum_op::subs, width_of(t), reg::zr, r, number(n), work_2);
    e_.jump_if(cond::equal, l);
  }
  void jump_if_below(reg r, type t, std::uint64_t n, label l) noexcept {
    sum(sum_op::subs, width_of(t), reg::zr, r, number(n), work_2);
    e_.jump_if(cond::below, l);
  }
  void jump_into(reg r, type t, const jump_table &table, label otherwise) noexcept {
    const width w = width_of(t);
    reg index = r;
    if (table.first != 0U) {
      sum(sum_op::sub, w, work_3, r, number(table.first), work_2);
      index = work_3;
    }
    if (!table.complete) {
      e_.compare(w, index, std::uint64_t{table.entries} - 1U);
      e_.jump_if(cond::above, otherwise);
    }
    e_.address_after(work_2, 12);
    e_.sum(sum_op::add, width::w64, work_2, work_2, index, part::u32, 2);
    e_.jump(work_2);
  }
  void table_entry(label l) noexcept { e_.jump(l); }
  void between_instructions() noexcept {}
  void after_jump() noexcept {}

  // --- Calls ---

  /** @brief The results of functions that C++ knows are in fewer registers. */
  [[nodiscard]] std::uint32_t most_results(ir::symbol s) const noexcept {
    return ir::is_called_internally(m_.symbols()[s.index].kind) ? passed_in_registers : 2U;
  }

  /** @brief Where the address of an indirect call is. */
  [[nodiscard]] place target_address(const ir::instruction &in) const noexcept {
    return operand(in, in.operand_count - std::size_t{1});
  }

  /** @brief The address of @p callee, an external or a link, to `work`. */
  void load_target(ir::symbol callee) noexcept {
    const literal l{e_.new_label(), callee};
    const auto added = literals_.try_push_back(l);
    check(added);
    e_.load_word(work, l.at);
    if (m_.symbols()[callee.index].kind == ir::symbol_kind::link) {
      e_.load(access::w64, work, work, 0);
    }
  }

  void call(const ir::instruction &in) noexcept {
    const ir::symbol callee{word(in, 0)};
    if (in.result_count > most_results(callee)) {
      refuse("the call has more results than there are registers for them");
      return;
    }
    for (std::uint32_t i = 0; i < ir::argument_count(in); ++i) {
      const place to = i < passed_in_registers ? in_register(static_cast<reg>(i))
                                               : on_stack(bytes(std::size_t{i} - passed_in_registers));
      add_move(to, operand(in, i + std::size_t{1}));
    }
    const bool indirect = ir::is_indirect(in.op);
    if (indirect) {
      add_move(in_register(work_3), target_address(in)); // no move changes it
    }
    do_moves();
    const bool external = m_.symbols()[callee.index].kind == ir::symbol_kind::external;
    if (indirect) {
      e_.call(work_3);
    } else if (external || m_.symbols()[callee.index].kind == ir::symbol_kind::link) {
      load_target(callee);
      e_.call(work);
    } else {
      e_.call(functions_[callee.index]);
    }
    for (std::uint32_t i = 0; i < in.result_count; ++i) {
      const place from = in_register(static_cast<reg>(i));
      if (external) {
        clear_above(f_.values()[std::size_t{in.first_result} + i].of, from);
      }
      add_move(result(in, i), from);
    }
    do_moves();
  }

  /** @brief Both functions are internal, by the rules of the IR. */
  void tail_call(const ir::instruction &in) noexcept {
    const ir::symbol callee{word(in, 0)};
    if (words_on_stack(ir::argument_count(in)) > words_on_stack(f_.blocks()[0].shape.parameter_count)) {
      refuse("the tail call passes more arguments on the stack than its function was given");
      return;
    }
    for (std::uint32_t i = 0; i < ir::argument_count(in); ++i) {
      add_move(given(i), operand(in, i + std::size_t{1}));
    }
    const bool indirect = ir::is_indirect(in.op);
    if (indirect) {
      add_move(in_register(work_3), target_address(in));
    }
    do_moves();
    epilogue();
    if (indirect) {
      e_.jump(work_3);
    } else if (m_.symbols()[callee.index].kind == ir::symbol_kind::link) {
      load_target(callee);
      e_.jump(work);
    } else {
      e_.jump(functions_[callee.index]);
    }
  }

  void ret(const ir::instruction &in) noexcept {
    if (in.operand_count > most_results(f_.self())) {
      refuse("the function has more results than there are registers for them");
      return;
    }
    for (std::uint32_t i = 0; i < in.operand_count; ++i) {
      add_move(in_register(static_cast<reg>(i)), operand(in, i));
    }
    do_moves();
    epilogue();
    e_.ret();
  }

  /** @brief The addresses of externals, after the code that needs them. */
  void finish() noexcept {
    if (literals_.empty()) {
      return;
    }
    e_.align(8);
    for (std::size_t i = 0; i < literals_.size(); ++i) {
      const literal l = literals_[i];
      e_.bind(l.at);
      const auto added = out_.addresses.try_push_back(address_slot{static_cast<std::uint32_t>(e_.size()), l.to});
      check(added);
      e_.word(0);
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

  reloco::span<const label> functions_;
  aarch64_options options_;
  reloco::vector<literal> literals_;
  reloco::array<reg, 12> saves_{}; ///< Pushed registers, from the lowest address on.
  std::size_t pushed_ = 0;         ///< How many of these there are, an even number.
  std::int32_t frame_ = 0;         ///< Bytes below them.
  cond flag_ = cond::equal;        ///< What holds if the value that is in the flags is true.
};

} // namespace detail::a64

MICROJIT_API reloco::expected<machine_code, ir::problem>
try_compile_aarch64(const ir::module &m, reloco::allocator_ref alloc, const aarch64_options &options) noexcept {
  for (const ir::function &f : m.functions()) {
    if (const auto fine = ir::verify(m, f, alloc); !fine) {
      return reloco::unexpected(fine.error());
    }
  }
  return detail::try_generate_module<detail::a64::machine>(
      m, alloc, arch::arch_id::aarch64, 16, arch::aarch64::encoder(alloc),
      [&](arch::aarch64::encoder &e, const ir::function &f, reloco::span<const arch::aarch64::label> functions,
          machine_code &out) noexcept {
        detail::a64::function_generator one(e, m, f, functions, options, out, alloc);
        return one.try_generate();
      });
}
