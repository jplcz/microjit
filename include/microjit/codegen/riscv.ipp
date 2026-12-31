// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file riscv.ipp
 * @brief Out-of-line bodies for `riscv.hpp`, which includes this inside `namespace microjit::codegen`.
 *
 * A register holds an `i32` extended with its sign, as the instructions for 32 bits leave it and the calling convention
 * wants it, and a value of fewer bits extended with zeros. In both forms, comparing whole registers without a sign
 * compares the values; for an `i32`, comparing with the sign does as well. Registers of 32 bits have no room above an
 * `i32`, so there it is what an `i64` is to those of 64.
 */

namespace detail::rv {

using arch::riscv::access;
using arch::riscv::cond;
using arch::riscv::distance;
using arch::riscv::encoder;
using arch::riscv::is_small;
using arch::riscv::label;
using arch::riscv::op;
using arch::riscv::op_imm;
using arch::riscv::reg;
using arch::riscv::shift_op;
using arch::riscv::unary_op;
using arch::riscv::width;
using ir::opcode;
using ir::type;

// These are never the home of a value: every instruction may use them. Moves only use the first two.
inline constexpr reg work = reg::t6;
inline constexpr reg work_2 = reg::t5;
inline constexpr reg work_3 = reg::t4;
inline constexpr reg work_4 = reg::t3;
inline constexpr reg far_base = reg::t2; ///< Only for reaching what is far from sp.

// In a function with atomic changes of less than a word, these are not either. Nothing else uses them.
inline constexpr reg loop_work = reg::t1;
inline constexpr reg loop_work_2 = reg::t0;

inline constexpr std::uint32_t passed_in_registers = 8;
inline constexpr reloco::array<std::uint8_t, passed_in_registers> argument_numbers{{10, 11, 12, 13, 14, 15, 16, 17}};
/** t0, t1 and a0 to a7; s1 to s11. */
inline constexpr register_file homes{0x0003FC60U, 0x0FFC0200U, argument_numbers};

/** @brief A comparison of two registers. */
struct truth {
  cond c = cond::equal;
  reg a = reg::zero;
  reg b = reg::zero;
};

/** @brief See `generator.hpp`. */
struct machine {
  using encoder = rv::encoder;
  using reg = rv::reg;
  using label = rv::label;
  using truth = rv::truth;
  using word = std::uint64_t;
  static constexpr reg work_2 = rv::work_2;
  static constexpr register_file homes = rv::homes;
  [[nodiscard]] static constexpr truth negate(truth t) noexcept {
    t.c = arch::riscv::negate(t.c);
    return t;
  }
  [[nodiscard]] static constexpr std::uint64_t held(type t, std::uint64_t bits) noexcept {
    return (t == type::i32 || t == type::f32) && (bits >> 31U & 1U) != 0U ? bits | 0xFFFFFFFF00000000U : bits;
  }
};

/** @brief The address of an external, in the code. */
struct literal {
  label at{};
  ir::symbol to{};
};

/**
 * @brief The words in which a function takes its arguments, or has its results: the first eight are a0 to a7, and the
 * rest is on the stack.
 *
 * It goes through the types that the function had before `i64` became pairs, if it did.
 */
class word_counter {
public:
  /** @brief The word for a value: the first of two for an `i64`, which is at a multiple of 8 on the stack. */
  [[nodiscard]] std::uint32_t next(bool is_pair) noexcept {
    if (is_pair && words_ > passed_in_registers) {
      words_ += words_ % 2U;
    }
    const std::uint32_t at = words_;
    words_ += is_pair ? 2U : 1U;
    return at;
  }
  /** @brief The same in a struct, where it always is at a multiple of 8. */
  [[nodiscard]] std::uint32_t next_member(bool is_pair) noexcept {
    words_ += is_pair ? words_ % 2U : 0U;
    return next(is_pair);
  }
  void skip() noexcept { ++words_; }
  [[nodiscard]] std::uint32_t words() const noexcept { return words_; }

private:
  std::uint32_t words_ = 0;
};

/** @brief Generates the code of one function. */
class RELOCO_OWNER function_generator : public generator_base<function_generator, machine> {
public:
  /** @p before is the module with `i64`, and @p m what it has become for registers of 32 bits, or else the same. */
  function_generator(encoder &e RELOCO_LIFETIMEBOUND, width registers, const ir::module &before RELOCO_LIFETIMEBOUND,
                     const ir::module &m RELOCO_LIFETIMEBOUND, const ir::function &f RELOCO_LIFETIMEBOUND,
                     reloco::span<const label> functions RELOCO_LIFETIMEBOUND, const riscv_options &options,
                     machine_code &out RELOCO_LIFETIMEBOUND, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : generator_base(e, m, f, out, alloc), before_(before), functions_(functions), options_(options),
        size_(registers == width::w64 ? 64U : 32U), literals_(alloc), words_(alloc) {
    word_bytes_ = size_ / 8U;
  }

private:
  friend generator_base;
  friend switch_writer<function_generator, label>;

  [[nodiscard]] selection_rules rules() const noexcept {
    selection_rules rules;
    rules.compare_and_use = true;
    rules.most_sum_shift = options_.zba ? 3 : 0;
    rules.pointer_bits = size_;
    return rules;
  }

  // --- Sizes ---

  /** @brief How many bits of a value count. */
  [[nodiscard]] unsigned bits_of(type t) const noexcept {
    return ir::is_integer(t) ? ir::integer_bits(t) : t == type::f32 ? 32U : size_;
  }
  /** @brief An `i32` or `f32` that does not fill a register. */
  [[nodiscard]] bool is_half(type t) const noexcept { return size_ == 64U && bits_of(t) == 32U; }
  [[nodiscard]] access access_of(type t) const noexcept {
    switch (bits_of(t)) {
    case 1:
    case 8:
      return access::u8;
    case 16:
      return access::u16;
    case 32:
      return access::s32;
    default:
      return access::w64;
    }
  }
  /** @brief For whole registers. */
  [[nodiscard]] access whole() const noexcept { return size_ == 64U ? access::w64 : access::s32; }

  // --- Calling conventions ---

  [[nodiscard]] bool is_internal(ir::symbol s) const noexcept {
    return ir::is_called_internally(m_.symbols()[s.index].kind);
  }
  [[nodiscard]] bool is_pair(type t) const noexcept { return size_ == 32U && t == type::i64; }
  /** @brief The results are in a struct in memory, whose address is the first argument. */
  [[nodiscard]] bool returns_struct(ir::symbol s) noexcept {
    return size_ == 32U && !is_internal(s) && before_.symbols()[s.index].shape.result_count > 1U &&
           place_results(s) > 2U;
  }
  /** @brief Fills `words_` with the word for each argument of @p s, and returns how many words there are. */
  [[nodiscard]] std::uint32_t place_arguments(ir::symbol s) noexcept {
    const bool in_struct = returns_struct(s);
    words_.clear();
    word_counter count;
    if (in_struct) {
      count.skip();
    }
    const ir::module &m = is_internal(s) ? m_ : before_;
    for (const type t : m.parameters(m.symbols()[s.index].shape)) {
      const std::uint32_t at = count.next(is_pair(t));
      add_words(at, is_pair(t));
    }
    return count.words();
  }
  /** @brief The same for the results: in registers, or in the struct. */
  [[nodiscard]] std::uint32_t place_results(ir::symbol s) noexcept {
    words_.clear();
    word_counter count;
    const ir::module &m = is_internal(s) ? m_ : before_;
    for (const type t : m.results(m.symbols()[s.index].shape)) {
      const std::uint32_t at = count.next_member(is_pair(t));
      add_words(at, is_pair(t));
    }
    return count.words();
  }
  void add_words(std::uint32_t at, bool both) noexcept {
    const auto added = words_.try_push_back(at);
    check(added);
    if (both) {
      const auto more = words_.try_push_back(at + 1U);
      check(more);
    }
  }

  // --- The frame, and above it the registers that were saved ---

  [[nodiscard]] static constexpr std::uint32_t words_on_stack(std::uint32_t count) noexcept {
    return count > passed_in_registers ? count - passed_in_registers : 0U;
  }
  [[nodiscard]] static constexpr reg argument(std::uint32_t i) noexcept {
    return static_cast<reg>(static_cast<std::uint32_t>(reg::a0) + i);
  }
  [[nodiscard]] place result_address() const noexcept { return own_word(0); }
  /** @brief The word @p i of the arguments that this function was given. */
  [[nodiscard]] place given(std::uint32_t i) const noexcept {
    return i < passed_in_registers ? in_register(argument(i))
                                   : on_stack(frame_ + bytes(pushed_ + (i - passed_in_registers)));
  }

  void lay_out_frame() noexcept {
    std::size_t outgoing = 0;
    bool calls = false;
    for (const ir::instruction &in : f_.instructions()) {
      if (!ir::is_call(in.op)) {
        continue; // the arguments of a tail call go where those of this function are
      }
      calls = true;
      const ir::symbol callee{word(in, 0)};
      const std::uint32_t arguments = words_on_stack(place_arguments(callee));
      const std::uint32_t results = returns_struct(callee) ? place_results(callee) : 0U;
      const std::size_t needed = std::size_t{arguments} + arguments % 2U + results;
      outgoing = outgoing < needed ? needed : outgoing;
    }
    if (calls) {
      push(reg::ra);
      push(reg::fp);
    }
    for (std::uint32_t left = homes_.used() & homes.kept; left != 0U; left &= left - 1U) {
      push(static_cast<reg>(reloco::trailing_zeros(left)));
    }
    outgoing += outgoing % 2U;
    std::size_t size = arrange_stack(outgoing, returns_struct(f_.self()) ? 1U : 0U);
    while ((size + pushed_) * word_bytes_ % 16U != 0U) { // as sp always is
      ++size;
    }
    if (size > options_.most_frame / word_bytes_ || size > 1U << 20U) {
      refuse("the function needs more stack than allowed");
      return;
    }
    frame_ = bytes(size);
  }
  void push(reg r) noexcept {
    saves_[pushed_] = r;
    ++pushed_;
  }
  /** @brief sp goes down in one step if everything can be reached then, or else first by what is pushed. */
  [[nodiscard]] std::int32_t first_step() const noexcept {
    const std::int32_t whole = frame_ + bytes(pushed_);
    return is_small(whole) ? whole : bytes(pushed_);
  }
  /** @brief The registers are saved from the highest address down, which makes the first two a frame record. */
  [[nodiscard]] std::int32_t save_offset(std::size_t i) const noexcept { return first_step() - bytes(i + 1U); }

  void prologue() noexcept {
    const std::int32_t first = first_step();
    move_stack(-first);
    for (std::size_t i = 0; i < pushed_; ++i) {
      e_.store(whole(), saves_[i], reg::sp, save_offset(i));
    }
    if (pushed_ > 0U && saves_[0] == reg::ra) {
      e_.alu(op_imm::add, reg::fp, reg::sp, first);
    }
    move_stack(first - frame_ - bytes(pushed_));
    if (returns_struct(f_.self())) {
      copy(result_address(), in_register(reg::a0));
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
  void move_stack(std::int32_t by) noexcept {
    if (is_small(by)) {
      if (by != 0) {
        e_.alu(op_imm::add, reg::sp, reg::sp, by);
      }
      return;
    }
    e_.load_immediate(far_base, static_cast<std::uint64_t>(std::int64_t{by}));
    e_.alu(op::add, reg::sp, reg::sp, far_base);
  }
  /** @brief Callers extend small values, but as their type in C++ says, which may be with a sign. */
  void clear_above(type t, const place &p) noexcept {
    if (bits_of(t) == size_) {
      return;
    }
    const reg r = in_some_register(p, work);
    cut(t, r, r);
    if (p.where == place::kind::stack) { // the words belong to the function that is called
      copy(p, in_register(r));
    }
  }
  void epilogue() noexcept {
    const std::int32_t first = first_step();
    move_stack(frame_ + bytes(pushed_) - first);
    for (std::size_t i = 0; i < pushed_; ++i) {
      e_.load(whole(), saves_[i], reg::sp, save_offset(i));
    }
    move_stack(first);
  }

  // --- Values ---

  struct address {
    reg base = reg::sp;
    std::int64_t offset = 0;
  };
  /** @brief The lowest 12 bits of @p offset, as a number with a sign; the rest is a multiple of 4096. */
  [[nodiscard]] static constexpr std::int64_t low_part(std::int64_t offset) noexcept {
    return ((offset % 4096) + 4096 + 2048) % 4096 - 2048;
  }
  /** @brief `base + offset`, with @p other for the part that is too great for an instruction. */
  [[nodiscard]] address reach(reg base, std::int64_t offset, reg other) noexcept {
    if (is_small(offset)) {
      return address{base, offset};
    }
    const std::int64_t low = low_part(offset);
    e_.load_immediate(other, static_cast<std::uint64_t>(offset - low));
    e_.alu(op::add, other, other, base);
    return address{other, low};
  }

  void copy(reg to, const place &from) noexcept {
    if (from.is_constant()) {
      e_.load_immediate(to, from.bits);
    } else if (from.where == place::kind::stack) {
      const address at = reach(reg::sp, from.offset, far_base);
      e_.load(whole(), to, at.base, at.offset);
    } else if (from.in != to) {
      e_.move(to, from.in);
    }
  }
  /** @brief May change `work` if @p from is not a register. */
  void copy(const place &to, const place &from) noexcept {
    if (to.where == place::kind::reg) {
      copy(to.in, from);
      return;
    }
    const reg r = in_some_register(from, work);
    const address at = reach(reg::sp, to.offset, far_base);
    e_.store(whole(), r, at.base, at.offset);
  }
  /** @brief A register that holds the value: its home, `zero`, or else @p other, into which it is loaded. */
  [[nodiscard]] reg in_some_register(const place &p, reg other) noexcept {
    if (p.where == place::kind::reg) {
      return p.in;
    }
    if (p.is_constant() && p.bits == 0U) {
      return reg::zero;
    }
    copy(other, p);
    return other;
  }
  /** @brief A register to compute @p to in, which may be that of an operand: for the last instruction. */
  [[nodiscard]] static reg last_register(const place &to) noexcept {
    return to.where == place::kind::reg ? to.in : work;
  }
  [[nodiscard]] static constexpr std::int64_t signed_bits(const place &p) noexcept {
    return static_cast<std::int64_t>(p.bits);
  }

  /** @brief The bits of @p t of @p from, whatever is above, as such a value is held. */
  void cut(type t, reg to, reg from) noexcept {
    switch (bits_of(t)) {
    case 1:
      return e_.alu(op_imm::and_, to, from, 1);
    case 8:
      return e_.alu(op_imm::and_, to, from, 255);
    case 16:
      if (options_.zbb) {
        return e_.unary(size_ == 64U ? unary_op::zext_h_64 : unary_op::zext_h_32, to, from);
      }
      e_.shift(shift_op::sll, to, from, size_ - 16U);
      return e_.shift(shift_op::srl, to, to, size_ - 16U);
    default:
      return is_half(t) ? e_.alu(op_imm::addw, to, from, 0) : copy(to, in_register(from));
    }
  }
  /** @brief What is left to do after an operation in the size of @p t: nothing for 32 and 64 bits. */
  void tidy(type t, reg r) noexcept {
    if (bits_of(t) < 32U) {
      cut(t, r, r);
    }
  }
  /** @brief The number in @p from without a sign, in a whole register. */
  void extend(type t, reg to, reg from) noexcept {
    if (!is_half(t)) {
      copy(to, in_register(from));
    } else if (options_.zba) {
      e_.alu(op::add_uw, to, from, reg::zero);
    } else {
      e_.shift(shift_op::sll, to, from, 32);
      e_.shift(shift_op::srl, to, to, 32);
    }
  }
  /** @brief The number in @p from with its sign, in a whole register. */
  void extend_sign(type t, reg to, reg from) noexcept {
    const unsigned bits = bits_of(t);
    if (bits >= 32U) {
      copy(to, in_register(from));
    } else if (options_.zbb && bits >= 8U) {
      e_.unary(bits == 8U ? unary_op::sext_b : unary_op::sext_h, to, from);
    } else {
      e_.shift(shift_op::sll, to, from, size_ - bits);
      e_.shift(shift_op::sra, to, to, size_ - bits);
    }
  }
  /** @brief The operand as a signed number, in some register. */
  [[nodiscard]] reg with_sign(type t, const place &p, reg other) noexcept {
    if (bits_of(t) >= 32U) {
      return in_some_register(p, other);
    }
    if (p.is_constant()) {
      e_.load_immediate(other, ir::eval_sext(t, type::i64, p.bits));
    } else {
      const reg r = in_some_register(p, other);
      extend_sign(t, other, r);
    }
    return other;
  }
  [[nodiscard]] reg with_sign_if(bool is_signed, type t, const place &p, reg other) noexcept {
    return is_signed ? with_sign(t, p, other) : in_some_register(p, other);
  }

  // --- Integers ---

  /** @brief @p one, or @p other for what does not fill a register. */
  template <class Op> [[nodiscard]] Op sized(type t, Op one, Op other) const noexcept {
    return is_half(t) ? other : one;
  }

  void integer(const ir::instruction &in) noexcept {
    switch (static_cast<ir::int_op>(in.sub)) {
    case ir::int_op::add:
      return add_or_subtract(in, false);
    case ir::int_op::sub:
      return add_or_subtract(in, true);
    case ir::int_op::and_:
      return bitwise(in, op::and_, op_imm::and_);
    case ir::int_op::or_:
      return bitwise(in, op::or_, op_imm::or_);
    case ir::int_op::xor_:
      return bitwise(in, op::xor_, op_imm::xor_);
    case ir::int_op::mul:
      return simple(in, sized(in.of, op::mul, op::mulw), false);
    case ir::int_op::umulh:
      return upper_product(in, false);
    case ir::int_op::smulh:
      return upper_product(in, true);
    case ir::int_op::udiv:
      return simple(in, sized(in.of, op::divu, op::divuw), false);
    case ir::int_op::sdiv:
      return simple(in, sized(in.of, op::div, op::divw), true);
    case ir::int_op::urem:
      return simple(in, sized(in.of, op::remu, op::remuw), false);
    case ir::int_op::srem:
      return simple(in, sized(in.of, op::rem, op::remw), true);
    case ir::int_op::shl:
      return shift(in, sized(in.of, op::sll, op::sllw), sized(in.of, shift_op::sll, shift_op::sllw));
    case ir::int_op::lshr:
      return shift(in, sized(in.of, op::srl, op::srlw), sized(in.of, shift_op::srl, shift_op::srlw));
    case ir::int_op::ashr:
      return shift(in, sized(in.of, op::sra, op::sraw), sized(in.of, shift_op::sra, shift_op::sraw));
    case ir::int_op::rotl:
      return rotate(in, true);
    case ir::int_op::rotr:
      return rotate(in, false);
    case ir::int_op::umin:
      return choice(in, cond::below, op::minu, false);
    case ir::int_op::umax:
      return choice(in, cond::above_equal, op::maxu, false);
    case ir::int_op::smin:
      return choice(in, cond::less, op::min, true);
    case ir::int_op::smax:
      return choice(in, cond::greater_equal, op::max, true);
    }
  }

  /** @brief One instruction, with both operands in registers. Division gives what the IR wants. */
  void simple(const ir::instruction &in, op o, bool is_signed) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    const reg a = with_sign_if(is_signed, in.of, operand(in, 0), work);
    const reg b = with_sign_if(is_signed, in.of, operand(in, 1), work_2);
    e_.alu(o, x, a, b);
    tidy(in.of, x);
    copy(to, in_register(x));
  }

  void add_or_subtract(const ir::instruction &in, bool subtracts) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    for (const std::size_t i : {std::size_t{1}, std::size_t{0}}) {
      if (!subtracts && takes(in, i, opcode::integer)) {
        const reg a = in_some_register(operand(in, 1U - i), work);
        add_shifted(x, word(in, i), a);
        if (is_half(in.of)) {
          cut(in.of, x, x);
        }
        copy(to, in_register(x));
        return;
      }
    }
    place a = operand(in, 0);
    place b = operand(in, 1);
    if (a.is_constant() && !subtracts) {
      std::swap(a, b);
    }
    const reg r = in_some_register(a, work);
    // The number to add for a constant; the one to subtract may have no opposite, but is too great then.
    const std::int64_t n = subtracts && b.bits != std::uint64_t{1} << 63U ? -signed_bits(b) : signed_bits(b);
    if (b.is_constant() && is_small(n)) {
      e_.alu(sized(in.of, op_imm::add, op_imm::addw), x, r, n);
    } else {
      const reg s = in_some_register(b, work_2);
      e_.alu(subtracts ? sized(in.of, op::sub, op::subw) : sized(in.of, op::add, op::addw), x, r, s);
    }
    tidy(in.of, x);
    copy(to, in_register(x));
  }
  /** @brief Adds @p base and @p v, which is an absorbed shift to the left by 0 to 3. */
  void add_shifted(reg to, std::uint32_t v, reg base) noexcept {
    const reloco::optional<ir::instruction> by = chosen_.absorbed(f_, v);
    const std::uint64_t amount = home(word(by.value(), 1)).bits;
    const reg index = in_some_register(home(word(by.value(), 0)), work_2);
    e_.alu(amount == 0U   ? op::add
           : amount == 1U ? op::sh1add
           : amount == 2U ? op::sh2add
                          : op::sh3add,
           to, index, base);
  }

  void bitwise(const ir::instruction &in, op o, op_imm with_number) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    place a = operand(in, 0);
    place b = operand(in, 1);
    if (a.is_constant()) {
      std::swap(a, b);
    }
    const reg r = in_some_register(a, work);
    if (b.is_constant() && is_small(signed_bits(b))) {
      e_.alu(with_number, x, r, signed_bits(b));
    } else {
      const reg s = in_some_register(b, work_2);
      e_.alu(o, x, r, s);
    }
    copy(to, in_register(x));
  }

  void upper_product(const ir::instruction &in, bool is_signed) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    const unsigned bits = bits_of(in.of);
    const reg a = with_sign_if(is_signed, in.of, operand(in, 0), work);
    const reg b = with_sign_if(is_signed, in.of, operand(in, 1), work_2);
    if (bits == size_) {
      e_.alu(is_signed ? op::mulh : op::mulhu, x, a, b);
    } else if (bits == 32U && !is_signed) {
      product_of_32(x, a, b);
      e_.shift(shift_op::sra, x, x, 32);
    } else {
      e_.alu(op::mul, x, a, b);
      e_.shift(shift_op::sra, x, x, bits);
      tidy(in.of, x);
    }
    copy(to, in_register(x));
  }
  /** @brief All 64 bits of the product without signs. The registers to work with are `work` and `work_2`. */
  void product_of_32(reg to, reg a, reg b) noexcept {
    e_.shift(shift_op::sll, work, a, 32);
    e_.shift(shift_op::sll, work_2, b, 32);
    e_.alu(op::mulhu, to, work, work_2);
  }

  /** @brief The amount modulo the bits of @p t, where the CPU does not do that itself. */
  [[nodiscard]] reg amount_of(type t, const place &by, reg other) noexcept {
    const reg n = in_some_register(by, other);
    if (bits_of(t) >= 32U) {
      return n;
    }
    e_.alu(op_imm::and_, other, n, bits_of(t) - 1U);
    return other;
  }

  void shift(const ir::instruction &in, op o, shift_op with_number) noexcept {
    const place to = result(in);
    const place by = operand(in, 1);
    const bool is_signed = in.sub == static_cast<std::uint8_t>(ir::int_op::ashr);
    const reg x = last_register(to);
    const reg a = with_sign_if(is_signed, in.of, operand(in, 0), work);
    if (by.is_constant()) {
      e_.shift(with_number, x, a, static_cast<unsigned>(by.bits % bits_of(in.of)));
    } else {
      const reg n = amount_of(in.of, by, work_2);
      e_.alu(o, x, a, n);
    }
    if (in.sub != static_cast<std::uint8_t>(ir::int_op::lshr)) {
      tidy(in.of, x);
    }
    copy(to, in_register(x));
  }

  void rotate(const ir::instruction &in, bool left) noexcept {
    const place to = result(in);
    const place by = operand(in, 1);
    const unsigned bits = bits_of(in.of);
    const reg x = last_register(to);
    const reg a = in_some_register(operand(in, 0), work);
    if (by.is_constant()) {
      const auto right = static_cast<unsigned>((left ? 0U - by.bits : by.bits) % bits);
      if (right == 0U) {
        copy(x, in_register(a));
      } else if (options_.zbb && bits >= 32U) {
        e_.shift(sized(in.of, shift_op::ror, shift_op::rorw), x, a, right);
      } else {
        e_.shift(sized(in.of, shift_op::srl, shift_op::srlw), work_3, a, right);
        e_.shift(sized(in.of, shift_op::sll, shift_op::sllw), x, a, bits - right);
        e_.alu(op::or_, x, x, work_3);
      }
    } else if (options_.zbb && bits >= 32U) {
      const reg n = in_some_register(by, work_2);
      e_.alu(left ? sized(in.of, op::rol, op::rolw) : sized(in.of, op::ror, op::rorw), x, a, n);
    } else {
      const reg n = amount_of(in.of, by, work_2);
      const op there = sized(in.of, op::sll, op::sllw);
      const op back = sized(in.of, op::srl, op::srlw);
      e_.alu(left ? there : back, work_3, a, n);
      e_.alu(op::sub, work_2, reg::zero, n);
      if (bits < 32U) {
        e_.alu(op_imm::and_, work_2, work_2, bits - 1U);
      }
      e_.alu(left ? back : there, x, a, work_2);
      e_.alu(op::or_, x, x, work_3);
    }
    tidy(in.of, x);
    copy(to, in_register(x));
  }

  /** @brief The first operand if @p first holds between the two, or else the second. */
  void choice(const ir::instruction &in, cond first, op o, bool is_signed) noexcept {
    const place to = result(in);
    const reg a = with_sign_if(is_signed, in.of, operand(in, 0), work);
    const reg b = with_sign_if(is_signed, in.of, operand(in, 1), work_2);
    const bool narrow = is_signed && bits_of(in.of) < 32U;
    if (!options_.zbb) {
      choose(narrow ? in_register(work_3) : to, truth{first, a, b}, in_register(a), in_register(b));
      if (narrow) {
        cut(in.of, work_3, work_3);
        copy(to, in_register(work_3));
      }
      return;
    }
    const reg x = last_register(to);
    e_.alu(o, x, a, b);
    if (narrow) {
      cut(in.of, x, x);
    }
    copy(to, in_register(x));
  }

  void unary(const ir::instruction &in) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    const unsigned bits = bits_of(in.of);
    const reg a = in_some_register(operand(in, 0), work);
    switch (static_cast<ir::int_unary_op>(in.sub)) {
    case ir::int_unary_op::neg:
      e_.alu(sized(in.of, op::sub, op::subw), x, reg::zero, a);
      tidy(in.of, x);
      break;
    case ir::int_unary_op::not_:
      e_.alu(op_imm::xor_, x, a, -1);
      tidy(in.of, x);
      break;
    case ir::int_unary_op::clz:
      leading_zeros(in.of, x, a);
      break;
    case ir::int_unary_op::ctz:
      trailing_zeros(in.of, x, a);
      break;
    case ir::int_unary_op::popcnt:
      if (options_.zbb) {
        e_.unary(sized(in.of, unary_op::cpop, unary_op::cpopw), x, a);
      } else {
        extend(in.of, work, a);
        count_bits(x, bits);
      }
      break;
    case ir::int_unary_op::bswap:
      swap_bytes(in.of, x, a);
      break;
    }
    copy(to, in_register(x));
  }

  void leading_zeros(type t, reg to, reg from) noexcept {
    const unsigned bits = bits_of(t);
    if (options_.zbb) {
      e_.unary(sized(t, unary_op::clz, unary_op::clzw), to, from);
      if (bits < 32U) {
        e_.alu(op_imm::add, to, to, -static_cast<std::int64_t>(size_ - bits));
      }
      return;
    }
    // Every bit below the first one becomes one as well. The others are counted.
    extend(t, work, from);
    for (unsigned by = 1; by < bits; by *= 2U) {
      e_.shift(shift_op::srl, work_2, work, by);
      e_.alu(op::or_, work, work, work_2);
    }
    count_bits(to, bits);
    e_.load_immediate(work_2, bits);
    e_.alu(op::sub, to, work_2, to);
  }
  void trailing_zeros(type t, reg to, reg from) noexcept {
    const unsigned bits = bits_of(t);
    if (bits < 32U) { // stops there
      e_.load_immediate(work_2, std::uint64_t{1} << bits);
      e_.alu(op::or_, work, from, work_2);
      from = work;
    }
    if (options_.zbb) {
      e_.unary(sized(t, unary_op::ctz, unary_op::ctzw), to, from);
      return;
    }
    // Ones where there were zeros below the first one.
    e_.alu(op_imm::add, work_2, from, -1);
    e_.alu(op_imm::xor_, work, from, -1);
    e_.alu(op::and_, work, work, work_2);
    extend(t, work, work);
    count_bits(to, bits < 32U ? 2U * bits : bits);
  }
  /** @brief @p byte in every byte of a register, or in its lowest 4 for up to 32 @p bits. Changes `work_4`. */
  void load_pattern(reg to, std::uint32_t half, unsigned bits) noexcept {
    if (bits <= 32U) {
      e_.load_immediate(to, half);
      return;
    }
    e_.load_immediate(to, static_cast<std::uint64_t>(std::int64_t{static_cast<std::int32_t>(half)}));
    e_.shift(shift_op::sll, work_4, to, 32);
    e_.alu(op::add, to, to, work_4);
    RELOCO_ASSERT((half >> 31U) == 0U, "riscv: the halves of a pattern would differ");
  }
  /** @brief How many of the lowest @p bits of `work` are 1; the others are 0. Changes all registers to work with. */
  void count_bits(reg to, unsigned bits) noexcept {
    // The sums of 2, 4 and 8 bits next to each other, and then of all bytes.
    load_pattern(work_3, 0x55555555U, bits);
    e_.shift(shift_op::srl, work_2, work, 1);
    e_.alu(op::and_, work_2, work_2, work_3);
    e_.alu(op::sub, work, work, work_2);
    load_pattern(work_3, 0x33333333U, bits);
    e_.shift(shift_op::srl, work_2, work, 2);
    e_.alu(op::and_, work_2, work_2, work_3);
    e_.alu(op::and_, work, work, work_3);
    e_.alu(op::add, work, work, work_2);
    load_pattern(work_3, 0x0F0F0F0FU, bits);
    e_.shift(shift_op::srl, work_2, work, 4);
    e_.alu(op::add, work, work, work_2);
    e_.alu(op::and_, work, work, work_3);
    load_pattern(work_3, 0x01010101U, bits);
    const bool half = size_ == 64U && bits <= 32U;
    e_.alu(half ? op::mulw : op::mul, work, work, work_3);
    e_.shift(half ? shift_op::srlw : shift_op::srl, to, work, bits <= 32U ? 24U : 56U);
  }

  /** @brief May change all registers to work with but `work_3`, unless it is @p to. */
  void swap_bytes(type t, reg to, reg from) noexcept {
    const unsigned bits = bits_of(t);
    if (options_.zbb) {
      e_.unary(size_ == 64U ? unary_op::rev8_64 : unary_op::rev8_32, to, from);
      if (bits < size_) {
        e_.shift(bits == 32U ? shift_op::sra : shift_op::srl, to, to, size_ - bits);
      }
      return;
    }
    if (bits == 16U) {
      e_.shift(shift_op::srl, work_2, from, 8);
      e_.shift(shift_op::sll, work, from, 8);
      e_.alu(op::or_, to, work, work_2);
      cut(t, to, to);
      return;
    }
    // Swaps bytes, then halves of 32 bits, and then halves of 64.
    e_.move(work, from);
    for (const unsigned by : {8U, 16U}) {
      if (by == 16U && bits == 32U) {
        break;
      }
      load_mask(work_2, by, bits);
      e_.shift(shift_op::srl, work_4, work, by);
      e_.alu(op::and_, work_4, work_4, work_2);
      e_.alu(op::and_, work, work, work_2);
      e_.shift(shift_op::sll, work, work, by);
      e_.alu(op::or_, work, work, work_4);
    }
    e_.shift(sized(t, shift_op::srl, shift_op::srlw), work_2, work, bits / 2U);
    e_.shift(sized(t, shift_op::sll, shift_op::sllw), work, work, bits / 2U);
    e_.alu(op::or_, to, work, work_2);
  }
  /** @brief Ones in every other group of @p by bits, the lowest one included. Changes `work_4`. */
  void load_mask(reg to, unsigned by, unsigned bits) noexcept {
    if (by == 8U) {
      load_pattern(to, 0x00FF00FFU, bits);
    } else {
      e_.load_immediate(to, 0x0000FFFF0000FFFFU);
    }
  }

  // --- Results with a flag ---

  [[nodiscard]] bool wants_flag(const ir::instruction &in) const noexcept {
    return chosen_.uses(in.first_result + 1U) != 0U;
  }
  /** @brief The results from two registers that are the home of no value. */
  void two_results(const ir::instruction &in, reg value, reg flag) noexcept {
    copy(result(in), in_register(value));
    if (wants_flag(in)) {
      copy(result(in, 1), in_register(flag));
    }
  }

  void overflow(const ir::instruction &in) noexcept {
    const auto what = static_cast<ir::overflow_op>(in.sub);
    const bool is_signed = what != ir::overflow_op::umul;
    const unsigned bits = bits_of(in.of);
    const reg a = with_sign_if(is_signed, in.of, operand(in, 0), work);
    const reg b = with_sign_if(is_signed, in.of, operand(in, 1), work_2);
    const bool multiplies = what == ir::overflow_op::smul || what == ir::overflow_op::umul;
    if (bits == size_ && !multiplies) {
      const bool adds = what == ir::overflow_op::sadd;
      e_.alu(adds ? op::add : op::sub, work_3, a, b);
      // Adding a negative number has to give less, and subtracting one more.
      e_.alu(op::slt, work_4, adds ? work_3 : a, adds ? a : work_3);
      e_.alu(op_imm::slt, work_2, b, 0);
      e_.alu(op::xor_, work_4, work_4, work_2);
      two_results(in, work_3, work_4);
      return;
    }
    if (bits == size_) {
      e_.alu(op::mul, work_3, a, b);
      e_.alu(is_signed ? op::mulh : op::mulhu, work_4, a, b);
      if (is_signed) {
        e_.shift(shift_op::sra, work, work_3, size_ - 1U);
        e_.alu(op::xor_, work_4, work_4, work);
      }
    } else if (!is_signed) {
      if (bits == 32U) {
        product_of_32(work_3, a, b);
      } else {
        e_.alu(op::mul, work_3, a, b);
      }
      e_.shift(shift_op::srl, work_4, work_3, bits);
      cut(in.of, work_3, work_3);
    } else {
      // The exact result is compared with what is left of it.
      e_.alu(multiplies ? op::mul : what == ir::overflow_op::sadd ? op::add : op::sub, work, a, b);
      cut(in.of, work_3, work);
      extend_sign(in.of, work_4, work_3);
      e_.alu(op::xor_, work_4, work_4, work);
    }
    e_.alu(op::sltu, work_4, reg::zero, work_4);
    two_results(in, work_3, work_4);
  }

  void with_carry(const ir::instruction &in, bool subtracts) noexcept {
    const unsigned bits = bits_of(in.of);
    const place carry = operand(in, 2);
    const bool starts = carry.is_constant() && carry.bits == 0U;
    const bool flag = wants_flag(in);
    const op o = subtracts ? sized(in.of, op::sub, op::subw) : sized(in.of, op::add, op::addw);
    const reg a = in_some_register(operand(in, 0), work);
    const reg b = in_some_register(operand(in, 1), work_2);
    e_.alu(o, work_3, a, b);
    if (bits < 32U) { // there is room above for the carry
      if (!starts) {
        const reg c = in_some_register(carry, work_4);
        e_.alu(o, work_3, work_3, c);
      }
      if (flag) {
        e_.shift(shift_op::srl, work_4, work_3, bits);
        e_.alu(op_imm::and_, work_4, work_4, 1); // for a difference, a part of the sign
      }
      cut(in.of, work_3, work_3);
      two_results(in, work_3, work_4);
      return;
    }
    if (flag) {
      e_.alu(op::sltu, work_4, subtracts ? a : work_3, subtracts ? b : a);
    }
    if (!starts) {
      const reg c = in_some_register(carry, work);
      if (flag) { // 0 - 1 borrows, and the greatest number + 1 carries
        e_.alu(o, work_2, work_3, c);
        e_.alu(op::sltu, work_3, subtracts ? work_3 : work_2, subtracts ? work_2 : work_3);
        e_.alu(op::or_, work_4, work_4, work_3);
        two_results(in, work_2, work_4);
        return;
      }
      e_.alu(o, work_3, work_3, c);
    }
    two_results(in, work_3, work_4);
  }

  // --- Conditions ---

  /** @brief What is returned holds if the `icmp` does. */
  [[nodiscard]] truth compare(const ir::instruction &in) noexcept {
    const auto c = static_cast<ir::int_cond>(in.sub);
    const bool is_signed = c >= ir::int_cond::slt;
    const reg a = with_sign_if(is_signed, in.of, operand(in, 0), work);
    const reg b = with_sign_if(is_signed, in.of, operand(in, 1), work_2);
    switch (c) {
    case ir::int_cond::eq:
      return truth{cond::equal, a, b};
    case ir::int_cond::ne:
      return truth{cond::not_equal, a, b};
    case ir::int_cond::ult:
      return truth{cond::below, a, b};
    case ir::int_cond::ule:
      return truth{cond::above_equal, b, a};
    case ir::int_cond::ugt:
      return truth{cond::below, b, a};
    case ir::int_cond::uge:
      return truth{cond::above_equal, a, b};
    case ir::int_cond::slt:
      return truth{cond::less, a, b};
    case ir::int_cond::sle:
      return truth{cond::greater_equal, b, a};
    case ir::int_cond::sgt:
      return truth{cond::less, b, a};
    case ir::int_cond::sge:
      return truth{cond::greater_equal, a, b};
    }
    return truth{};
  }

  /** @brief Tests the `i1` @p v; what is returned holds if it is true. May change the first two registers to work with.
   */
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
    const reg r = in_some_register(home(v), work);
    return truth{cond::not_equal, r, reg::zero};
  }

  /** @brief 1 if @p t holds, or else 0. */
  void to_number(reg to, truth t) noexcept {
    switch (t.c) {
    case cond::equal:
    case cond::not_equal: {
      reg differs = t.a;
      if (t.b != reg::zero) {
        e_.alu(op::xor_, to, t.a, t.b);
        differs = to;
      }
      if (t.c == cond::equal) {
        e_.alu(op_imm::sltu, to, differs, 1);
      } else {
        e_.alu(op::sltu, to, reg::zero, differs);
      }
      return;
    }
    case cond::less:
    case cond::greater_equal:
      e_.alu(op::slt, to, t.a, t.b);
      break;
    case cond::below:
    case cond::above_equal:
      e_.alu(op::sltu, to, t.a, t.b);
      break;
    }
    if (t.c == cond::greater_equal || t.c == cond::above_equal) {
      e_.alu(op_imm::xor_, to, to, 1);
    }
  }

  void comparison(const ir::instruction &in) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    const auto c = static_cast<ir::int_cond>(in.sub);
    const bool is_signed = c == ir::int_cond::slt || c == ir::int_cond::sge;
    const bool ordered = is_signed || c == ir::int_cond::ult || c == ir::int_cond::uge;
    const place b = operand(in, 1);
    const std::uint64_t n = is_signed && bits_of(in.of) < 32U ? ir::eval_sext(in.of, type::i64, b.bits) : b.bits;
    if (ordered && b.is_constant() && is_small(static_cast<std::int64_t>(n))) {
      const reg a = with_sign_if(is_signed, in.of, operand(in, 0), work);
      e_.alu(is_signed ? op_imm::slt : op_imm::sltu, x, a, static_cast<std::int64_t>(n));
      if (c == ir::int_cond::sge || c == ir::int_cond::uge) {
        e_.alu(op_imm::xor_, x, x, 1);
      }
    } else {
      const truth t = compare(in);
      to_number(x, t);
    }
    copy(to, in_register(x));
  }

  void select(const ir::instruction &in) noexcept {
    const truth t = condition(word(in, 0));
    const place to = result(in);
    const place a = operand(in, 1);
    const place b = operand(in, 2);
    if (!options_.zicond) {
      choose(to, t, a, b);
      return;
    }
    // Zero, unless the condition is as it should be.
    reg c = t.a;
    const bool is_number = t.b == reg::zero && (t.c == cond::equal || t.c == cond::not_equal);
    if (!is_number) {
      to_number(work_3, t);
      c = work_3;
    }
    const bool opposite = is_number && t.c == cond::equal;
    const bool takes_a = !(a.is_constant() && a.bits == 0U);
    const bool takes_b = !(b.is_constant() && b.bits == 0U);
    if (c == work) { // which is needed for `a`
      e_.move(work_3, work);
      c = work_3;
    }
    if (takes_a) {
      const reg r = in_some_register(a, work);
      e_.alu(opposite ? op::czero_nez : op::czero_eqz, work_4, r, c);
    }
    if (takes_b) {
      const reg r = in_some_register(b, work);
      e_.alu(opposite ? op::czero_eqz : op::czero_nez, work_2, r, c);
    }
    const reg x = last_register(to);
    if (takes_a && takes_b) {
      e_.alu(op::or_, x, work_4, work_2);
    } else {
      copy(x, takes_a ? in_register(work_4) : takes_b ? in_register(work_2) : number(0));
    }
    copy(to, in_register(x));
  }

  /** @brief @p a if @p t holds, or else @p b: one is there first, and a branch jumps over the other. */
  void choose(const place &to, truth t, const place &a, const place &b) noexcept {
    const bool direct = to.where == place::kind::reg && to.in != t.a && to.in != t.b;
    const reg x = direct ? to.in : work_3;
    const bool has_b = b.is(x);
    if (!has_b) {
      copy(x, a);
    }
    const label over = e_.new_label();
    const truth skips = has_b ? machine::negate(t) : t;
    e_.branch_over(skips.c, skips.a, skips.b, over);
    copy(x, has_b ? a : b);
    e_.bind(over);
    copy(to, in_register(x));
  }

  // --- Conversions and addresses ---

  void convert(const ir::instruction &in) noexcept {
    const type from = f_.values()[word(in, 0)].of;
    const place to = result(in);
    const reg x = last_register(to);
    const reg a = in_some_register(operand(in, 0), work);
    if (in.op == opcode::sext) {
      extend_sign(from, x, a);
      tidy(in.of, x);
    } else if (in.op == opcode::trunc || in.op == opcode::ptrtoint) {
      cut(in.of, x, a);
    } else {
      extend(from, x, a);
    }
    copy(to, in_register(x));
  }

  /** @brief The address of memory in the frame. */
  void stack_slot(const ir::instruction &in) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    const std::uint32_t offset = take_area();
    const address at = reach(reg::sp, offset, work);
    e_.alu(op_imm::add, x, at.base, at.offset);
    copy(to, in_register(x));
  }

  void pointer(const ir::instruction &in) noexcept {
    const place to = result(in);
    const reg x = last_register(to);
    const reg base = in_some_register(operand(in, 0), work);
    if (takes(in, 1, opcode::integer)) {
      add_shifted(x, word(in, 1), base);
      copy(to, in_register(x));
      return;
    }
    const place by = operand(in, 1);
    const bool is_signed = in.op == opcode::ptradd_s;
    if (by.is_constant()) {
      const std::uint64_t bits = bits_of(in.of) == 32U ? by.bits & 0xFFFFFFFFU : by.bits;
      add_number(x, base, is_signed ? ir::eval_sext(in.of, type::i64, bits) : bits);
    } else if (!is_signed && is_half(in.of) && options_.zba) {
      const reg index = in_some_register(by, work_2);
      e_.alu(op::add_uw, x, index, base);
    } else if (!is_signed && is_half(in.of)) {
      const reg index = in_some_register(by, work_2);
      extend(in.of, work_2, index);
      e_.alu(op::add, x, base, work_2);
    } else {
      const reg index = with_sign_if(is_signed, in.of, by, work_2);
      e_.alu(op::add, x, base, index);
    }
    copy(to, in_register(x));
  }
  void add_number(reg to, reg a, std::uint64_t n) noexcept {
    if (is_small(static_cast<std::int64_t>(n))) {
      e_.alu(op_imm::add, to, a, static_cast<std::int64_t>(n));
      return;
    }
    e_.load_immediate(work_2, n);
    e_.alu(op::add, to, a, work_2);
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
    const place to = stores ? place{} : result(in);
    reg x = last_register(to);
    if (stores) {
      x = in_some_register(operand(in, 2), work_3);
      if (swaps) {
        swap_bytes(in.of, work_3, x);
        x = work_3;
      }
    }
    const reg pointer = in_some_register(home(word(in, pointer_at)), work);
    const address at = reach(pointer, static_cast<std::int32_t>(word(in, 1)), work_2);
    if (stores) {
      e_.store(access_of(in.of), x, at.base, at.offset);
    } else {
      e_.load(access_of(in.of), x, at.base, at.offset);
      if (swaps) {
        swap_bytes(in.of, x, x);
      }
      copy(to, in_register(x));
    }
    if (has_slow) {
      e_.bind(back);
    }
  }

  // --- Atomics ---

  [[nodiscard]] register_file registers() const noexcept {
    constexpr std::uint32_t taken = 1U << static_cast<unsigned>(loop_work) | 1U << static_cast<unsigned>(loop_work_2);
    return registers_without(taken, [&](const ir::instruction &in) {
      return (in.op == opcode::atomic_cmpxchg || in.op == opcode::atomic_rmw) && bits_of(in.of) < 32U;
    });
  }

  void atomic(const ir::instruction &in) noexcept {
    if (!options_.a) {
      refuse("atomic accesses need the extension A");
      return;
    }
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

  static constexpr unsigned load_bit = 2;
  static constexpr unsigned store_bit = 1;

  void fence(ir::memory_order order) noexcept {
    switch (order) {
    case ir::memory_order::acquire:
      return e_.fence(load_bit, load_bit | store_bit);
    case ir::memory_order::release:
      return e_.fence(load_bit | store_bit, store_bit);
    case ir::memory_order::acq_rel:
      return e_.fence_tso();
    default:
      return e_.fence(load_bit | store_bit, load_bit | store_bit);
    }
  }
  void fence_if(bool needed, ir::memory_order order) noexcept {
    if (needed) {
      fence(order);
    }
  }

  void atomic_load(const ir::instruction &in) noexcept {
    const ir::memory_order order = ir::order_of(in);
    const place to = result(in);
    const reg x = last_register(to);
    const reg pointer = in_some_register(operand(in, 2), work);
    const address at = reach(pointer, static_cast<std::int32_t>(word(in, 1)), work_2);
    fence_if(order == ir::memory_order::seq_cst, order);
    e_.load(access_of(in.of), x, at.base, at.offset);
    fence_if(ir::acquires(order), ir::memory_order::acquire);
    copy(to, in_register(x));
  }
  void atomic_store(const ir::instruction &in) noexcept {
    const ir::memory_order order = ir::order_of(in);
    const reg x = in_some_register(operand(in, 2), work_3);
    const reg pointer = in_some_register(operand(in, 3), work);
    const address at = reach(pointer, static_cast<std::int32_t>(word(in, 1)), work_2);
    fence_if(ir::releases(order), ir::memory_order::release);
    e_.store(access_of(in.of), x, at.base, at.offset);
    fence_if(order == ir::memory_order::seq_cst, order); // as compilers do, for loads without a fence before them
  }

  /** @brief A register with the address of the memory. May change `work` and `work_2`. */
  [[nodiscard]] reg atomic_place(const ir::instruction &in) noexcept {
    const reg pointer = in_some_register(operand(in, ir::pointer_operand(in.op)), work);
    const address at = reach(pointer, static_cast<std::int32_t>(word(in, 1)), work_2);
    if (at.offset == 0) {
      return at.base;
    }
    e_.alu(op_imm::add, work, at.base, at.offset);
    return work;
  }

  void atomic_change(const ir::instruction &in) noexcept {
    if (bits_of(in.of) < 32U) {
      small_change(in);
      return;
    }
    const ir::memory_order order = ir::order_of(in);
    const reg at = atomic_place(in);
    const reg by = in_some_register(operand(in, 2), work_2);
    if (chosen_.uses(in.first_result) == 0U) {
      e_.atomic(name_of(ir::atomic_op_of(in)), access_of(in.of), ir::acquires(order), ir::releases(order), reg::zero,
                by, at);
      return;
    }
    const place to = result(in);
    const reg x = last_register(to);
    e_.atomic(name_of(ir::atomic_op_of(in)), access_of(in.of), ir::acquires(order), ir::releases(order), x, by, at);
    copy(to, in_register(x));
  }
  [[nodiscard]] static constexpr arch::riscv::atomic_op name_of(ir::atomic_op op) noexcept {
    using arch::riscv::atomic_op;
    constexpr reloco::array<atomic_op, 9> names{{atomic_op::add, atomic_op::and_, atomic_op::or_, atomic_op::xor_,
                                                 atomic_op::swap, atomic_op::minu, atomic_op::maxu, atomic_op::min,
                                                 atomic_op::max}};
    return names[static_cast<std::size_t>(op)];
  }

  void atomic_exchange(const ir::instruction &in) noexcept {
    if (bits_of(in.of) < 32U) {
      small_exchange(in);
      return;
    }
    const ir::memory_order order = ir::order_of(in);
    const access how = access_of(in.of);
    const reg at = atomic_place(in);
    const reg expected = in_some_register(operand(in, 2), work_2);
    const reg wanted = in_some_register(operand(in, 3), far_base); // the last one that may be far from sp
    const label again = e_.new_label();
    const label done = e_.new_label();
    e_.bind(again);
    e_.load_reserved(how, ir::acquires(order), order == ir::memory_order::seq_cst, work_3, at);
    e_.branch_over(cond::not_equal, work_3, expected, done);
    e_.store_conditional(how, ir::releases(order), work_4, wanted, at);
    e_.branch(cond::not_equal, work_4, reg::zero, again);
    e_.bind(done);
    exchanged(in, work_3, expected);
  }
  /** @brief It was stored if what was there is what was expected. */
  void exchanged(const ir::instruction &in, reg old, reg expected) noexcept {
    if (wants_flag(in)) {
      e_.alu(op::xor_, work, old, expected);
      e_.alu(op_imm::sltu, work, work, 1);
    }
    two_results(in, old, work);
  }

  // There are only atomic accesses of whole words. For less, `work` is the address of the word, `work_2` how far the
  // part is from its lowest bit, `work_3` the word, and `work_4` the part. Of the loop, the CPU only promises that it
  // ends if it has at most 16 simple instructions.

  void find_part(const ir::instruction &in) noexcept {
    const reg at = atomic_place(in);
    e_.alu(op_imm::and_, work_2, at, 3);
    e_.shift(shift_op::sll, work_2, work_2, 3);
    e_.alu(op_imm::and_, work, at, -4);
  }
  void load_part(const ir::instruction &in) noexcept {
    const ir::memory_order order = ir::order_of(in);
    e_.load_reserved(access::s32, ir::acquires(order), order == ir::memory_order::seq_cst, work_3, work);
    e_.alu(op::srl, work_4, work_3, work_2);
    cut(in.of, work_4, work_4);
  }
  /** @brief Stores the word, in which the bits of `far_base` are changed in the part. */
  void store_part(const ir::instruction &in, label again) noexcept {
    e_.alu(op::sll, far_base, far_base, work_2);
    e_.alu(op::xor_, far_base, far_base, work_3);
    e_.store_conditional(access::s32, ir::releases(ir::order_of(in)), far_base, far_base, work);
    e_.branch(cond::not_equal, far_base, reg::zero, again);
  }

  void small_change(const ir::instruction &in) noexcept {
    const ir::atomic_op op = ir::atomic_op_of(in);
    const bool is_signed = op == ir::atomic_op::smin || op == ir::atomic_op::smax;
    find_part(in);
    const reg by = with_sign_if(is_signed, in.of, operand(in, 2), loop_work);
    const label again = e_.new_label();
    e_.bind(again);
    load_part(in);
    change(in, by);
    e_.alu(op::xor_, far_base, far_base, work_4);
    cut(in.of, far_base, far_base);
    store_part(in, again);
    copy(result(in), in_register(work_4));
  }
  /** @brief `far_base` becomes what to store in the part `work_4`. Bits above do not matter. */
  void change(const ir::instruction &in, reg by) noexcept {
    const ir::atomic_op op = ir::atomic_op_of(in);
    switch (op) {
    case ir::atomic_op::add:
      return e_.alu(rv::op::add, far_base, work_4, by);
    case ir::atomic_op::and_:
      return e_.alu(rv::op::and_, far_base, work_4, by);
    case ir::atomic_op::or_:
      return e_.alu(rv::op::or_, far_base, work_4, by);
    case ir::atomic_op::xor_:
      return e_.alu(rv::op::xor_, far_base, work_4, by);
    case ir::atomic_op::xchg:
      return e_.move(far_base, by);
    default:
      break;
    }
    const bool is_signed = op == ir::atomic_op::smin || op == ir::atomic_op::smax;
    const bool least = op == ir::atomic_op::smin || op == ir::atomic_op::umin;
    if (is_signed) {
      extend_sign(in.of, far_base, work_4);
    } else {
      e_.move(far_base, work_4);
    }
    const label stays = e_.new_label();
    e_.branch_over(is_signed ? cond::greater_equal : cond::above_equal, least ? by : far_base, least ? far_base : by,
                   stays);
    e_.move(far_base, by);
    e_.bind(stays);
  }

  void small_exchange(const ir::instruction &in) noexcept {
    find_part(in);
    const reg expected = in_some_register(operand(in, 2), loop_work);
    const reg wanted = in_some_register(operand(in, 3), loop_work_2);
    const label again = e_.new_label();
    const label done = e_.new_label();
    e_.bind(again);
    load_part(in);
    e_.branch_over(cond::not_equal, work_4, expected, done);
    e_.alu(op::xor_, far_base, expected, wanted);
    store_part(in, again);
    e_.bind(done);
    exchanged(in, work_4, expected);
  }

  // --- What generator_base asks for ---

  void jump_if(truth t, label l) noexcept { e_.branch(t.c, t.a, t.b, l); }
  void note_site(std::uint32_t which) noexcept { copy(on_stack(site_number()), number(which)); }
  void jump_unless_site(std::uint32_t which, label l) noexcept {
    copy(work, on_stack(site_number()));
    const reg n = in_some_register(number(which), work_2);
    e_.branch(cond::not_equal, work, n, l);
  }

  // --- Many ways: see `switching.hpp` ---

  [[nodiscard]] reg switched(const ir::instruction &in) noexcept { return in_some_register(operand(in, 0), work); }
  void jump_if_equal(reg r, type t, std::uint64_t n, label l) noexcept {
    const reg by = case_register(t, n);
    e_.branch(cond::equal, r, by, l);
  }
  void jump_if_below(reg r, type t, std::uint64_t n, label l) noexcept {
    const reg by = case_register(t, n);
    e_.branch(cond::below, r, by, l);
  }
  /** @brief Also for an `i32`: all are held with a sign, which leaves them in the same order. */
  [[nodiscard]] reg case_register(type t, std::uint64_t n) noexcept {
    return n == 0U ? reg::zero : in_some_register(number(machine::held(t, n)), work_2);
  }
  void jump_into(reg r, type t, const jump_table &table, label otherwise) noexcept {
    reg index = r;
    if (table.first != 0U) {
      const std::uint64_t less = machine::held(t, 0U - table.first);
      if (is_small(static_cast<std::int64_t>(less))) {
        e_.alu(sized(t, op_imm::add, op_imm::addw), work_3, r, static_cast<std::int64_t>(less));
      } else {
        const reg by = case_register(t, table.first);
        e_.alu(sized(t, op::sub, op::subw), work_3, r, by);
      }
      index = work_3;
    }
    if (!table.complete) {
      e_.load_immediate(work_2, table.entries);
      e_.branch(cond::above_equal, index, work_2, otherwise);
    }
    // Four instructions, the last of which jumps to an entry after them.
    e_.shift(shift_op::sll, work_3, index, 2);
    e_.address_here(work_2);
    e_.alu(op::add, work_2, work_2, work_3);
    e_.jump(work_2, 12);
  }
  void table_entry(label l) noexcept { e_.jump(l); }
  void between_instructions() noexcept {}
  void after_jump() noexcept {}

  // --- Calls ---

  /** @brief Whether @p count words of results are more than the registers for them. */
  [[nodiscard]] bool too_many_results(ir::symbol s, std::uint32_t count) const noexcept {
    return count > (is_internal(s) ? passed_in_registers : 2U);
  }

  /** @brief Moves the arguments of a call to where @p callee takes them, and the address of an indirect
   * one to `work_3`; @p in_place are its words on the stack. */
  void pass_to(const ir::instruction &in, ir::symbol callee, bool in_place) noexcept {
    static_cast<void>(place_arguments(callee));
    for (std::uint32_t i = 0; i < ir::argument_count(in) && !failed_; ++i) {
      const std::uint32_t at = words_[i];
      const place to =
          at < passed_in_registers || in_place ? given(at) : on_stack(bytes(std::size_t{at} - passed_in_registers));
      add_move(to, operand(in, i + std::size_t{1}));
    }
    if (ir::is_indirect(in.op)) {
      add_move(in_register(work_3), operand(in, in.operand_count - std::size_t{1})); // no move changes it
    }
    do_moves();
  }

  /** @brief The address of @p callee, an external or a link, to `work`. */
  void load_target(ir::symbol callee) noexcept {
    const literal l{e_.new_label(), callee};
    const auto added = literals_.try_push_back(l);
    check(added);
    e_.load_word(work, l.at);
    if (m_.symbols()[callee.index].kind == ir::symbol_kind::link) {
      e_.load(whole(), work, work, 0);
    }
  }

  void call(const ir::instruction &in) noexcept {
    const ir::symbol callee{word(in, 0)};
    const bool in_memory = returns_struct(callee);
    if (!in_memory && too_many_results(callee, in.result_count)) {
      refuse("the call has more results than there are registers for them");
      return;
    }
    // The struct is after the arguments on the stack.
    const std::uint32_t on_the_stack = words_on_stack(place_arguments(callee));
    const std::uint32_t area = on_the_stack + on_the_stack % 2U;
    pass_to(in, callee, false);
    if (in_memory) {
      const address at = reach(reg::sp, bytes(area), work);
      e_.alu(op_imm::add, reg::a0, at.base, at.offset);
    }
    if (ir::is_indirect(in.op)) {
      e_.call(work_3);
    } else if (!ir::has_body(m_.symbols()[callee.index].kind)) {
      load_target(callee);
      e_.call(work);
    } else {
      e_.call(functions_[callee.index]);
    }
    static_cast<void>(place_results(callee));
    for (std::uint32_t i = 0; i < in.result_count && !failed_; ++i) {
      const std::uint32_t at = words_[i];
      const place from = in_memory ? on_stack(bytes(std::size_t{area} + at)) : in_register(argument(at));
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
    const std::uint32_t passed_words = place_arguments(callee);
    if (words_on_stack(passed_words) > words_on_stack(own)) {
      refuse("the tail call passes more arguments on the stack than its function was given");
      return;
    }
    pass_to(in, callee, true);
    epilogue();
    if (ir::is_indirect(in.op)) {
      e_.jump(work_3);
    } else if (m_.symbols()[callee.index].kind == ir::symbol_kind::link) {
      load_target(callee);
      e_.jump(work);
    } else {
      e_.jump_to_function(functions_[callee.index], work);
    }
  }

  void ret(const ir::instruction &in) noexcept {
    const bool in_memory = returns_struct(f_.self());
    if (!in_memory && too_many_results(f_.self(), in.operand_count)) {
      refuse("the function has more results than there are registers for them");
      return;
    }
    static_cast<void>(place_results(f_.self()));
    if (in_memory) {
      copy(work_2, result_address());
    }
    for (std::uint32_t i = 0; i < in.operand_count && !failed_; ++i) {
      if (in_memory) {
        const reg r = in_some_register(operand(in, i), work);
        const address at = reach(work_2, bytes(words_[i]), work_3);
        e_.store(whole(), r, at.base, at.offset);
      } else {
        add_move(in_register(argument(words_[i])), operand(in, i));
      }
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
    e_.align(word_bytes_);
    for (std::size_t i = 0; i < literals_.size(); ++i) {
      const literal l = literals_[i];
      e_.bind(l.at);
      const auto added = out_.addresses.try_push_back(address_slot{static_cast<std::uint32_t>(e_.size()), l.to});
      check(added);
      for (std::size_t each = 0; each < word_bytes_; each += 4U) {
        e_.word(0);
      }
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
  riscv_options options_;
  unsigned size_; ///< Bits of a register.
  reloco::vector<literal> literals_;
  reloco::vector<std::uint32_t> words_; ///< See `place_arguments` and `place_results`.
  reloco::array<reg, 13> saves_{};      ///< Saved registers, from the highest address down.
  std::size_t pushed_ = 0;              ///< How many of these there are.
  std::int32_t frame_ = 0;              ///< Bytes below them.
};

/** @brief Generates code for @p m, which @p before has become if registers have 32 bits. */
[[nodiscard]] MICROJIT_API reloco::expected<machine_code, ir::problem>
try_compile(const ir::module &before, const ir::module &m, width registers,
            reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND, const riscv_options &options) noexcept {
  const auto compile = [&](distance d) noexcept {
    return try_generate_module<machine>(
        m, alloc, registers == width::w64 ? arch::arch_id::riscv64 : arch::arch_id::riscv32, 16,
        encoder(alloc, registers, d),
        [&](encoder &e, const ir::function &f, reloco::span<const label> functions, machine_code &out) noexcept {
          function_generator one(e, registers, before, m, f, functions, options, out, alloc);
          return one.try_generate();
        });
  };
  // Branches reach 4 KiB, which is enough for most functions. Only if not, all get longer ones.
  auto code = compile(distance::near);
  if (!code && code.error().code == reloco::error::out_of_range) {
    return compile(distance::far);
  }
  return code;
}

} // namespace detail::rv

MICROJIT_API reloco::expected<machine_code, ir::problem>
try_compile_riscv64(const ir::module &m, reloco::allocator_ref alloc, const riscv_options &options) noexcept {
  for (const ir::function &f : m.functions()) {
    if (const auto fine = ir::verify(m, f, alloc); !fine) {
      return reloco::unexpected(fine.error());
    }
  }
  return detail::rv::try_compile(m, m, arch::riscv::width::w64, alloc, options);
}

MICROJIT_API reloco::expected<machine_code, ir::problem>
try_compile_riscv32(const ir::module &m, reloco::allocator_ref alloc, const riscv_options &options) noexcept {
  for (const ir::function &f : m.functions()) {
    if (const auto fine = ir::verify(m, f, alloc); !fine) {
      return reloco::unexpected(fine.error());
    }
  }
  const auto lowered = ir::try_lower_long(m, alloc);
  if (!lowered) {
    return reloco::unexpected(lowered.error());
  }
  return detail::rv::try_compile(m, lowered.value(), arch::riscv::width::w32, alloc, options);
}
