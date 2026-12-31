// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file lower_long.ipp
 * @brief Out-of-line bodies for `lower_long.hpp`, which includes this inside `namespace microjit::ir`.
 */

namespace detail {

/** @brief The two halves of an `i64`, or some other value as `low` alone. */
struct halves {
  value low{};
  value high{};
};

/** @brief The functions that divide. They are found when the first division needs them. */
struct long_helpers {
  symbol unsigned_{};
  symbol signed_{};
};

/** @brief An operand of 32 bits: a value, or a number that becomes a constant. */
struct term {
  // NOLINTNEXTLINE(google-explicit-constructor): so that both can be written as they are
  constexpr term(value from) noexcept : v(from) {}
  // NOLINTNEXTLINE(google-explicit-constructor)
  constexpr term(std::uint32_t from) noexcept : n(from) {}
  value v{};
  std::uint32_t n = 0;
};

/** @brief A builder that also has the operations on `i64`, as sequences on halves. */
class RELOCO_POINTER long_builder : public builder {
public:
  using builder::builder;

  struct with_flag {
    halves result{};
    value flag{};
  };

  [[nodiscard]] value get(term t) noexcept { return t.v.valid() ? t.v : constant(type::i32, t.n); }
  [[nodiscard]] value op(int_op o, term a, term b) noexcept {
    const value first = get(a);
    const value second = get(b);
    const value_info one = built().values()[first.valid() ? first.index : 0U];
    const value_info other = built().values()[second.valid() ? second.index : 0U];
    if (ok() && one.kind == value_kind::constant && other.kind == value_kind::constant) {
      const std::uint64_t made =
          eval(o, type::i32, built().constants()[one.definition], built().constants()[other.definition]);
      return constant(type::i32, made);
    }
    return integer(o, first, second);
  }
  [[nodiscard]] value test(int_cond c, term a, term b) noexcept {
    const value first = get(a);
    const value second = get(b);
    return icmp(c, first, second);
  }
  [[nodiscard]] value opposite(value truth) noexcept {
    const value one = constant(type::i1, 1);
    return integer(int_op::xor_, truth, one);
  }

  [[nodiscard]] halves each(int_op o, halves a, halves b) noexcept {
    const value low = op(o, a.low, b.low);
    const value high = op(o, a.high, b.high);
    return {low, high};
  }
  [[nodiscard]] halves choose(value condition, halves a, halves b) noexcept {
    const value low = select(condition, a.low, b.low);
    const value high = select(condition, a.high, b.high);
    return {low, high};
  }

  [[nodiscard]] with_flag add(halves a, halves b, value carry) noexcept {
    const value_pair low = add_carry(a.low, b.low, carry);
    const value_pair high = add_carry(a.high, b.high, low.second);
    return {{low.first, high.first}, high.second};
  }
  [[nodiscard]] with_flag subtract(halves a, halves b, value borrow) noexcept {
    const value_pair low = sub_borrow(a.low, b.low, borrow);
    const value_pair high = sub_borrow(a.high, b.high, low.second);
    return {{low.first, high.first}, high.second};
  }
  [[nodiscard]] with_flag add(halves a, halves b) noexcept {
    const value carry = constant(type::i1, 0);
    return add(a, b, carry);
  }
  [[nodiscard]] with_flag subtract(halves a, halves b) noexcept {
    const value borrow = constant(type::i1, 0);
    return subtract(a, b, borrow);
  }
  [[nodiscard]] halves negative(halves a) noexcept {
    const value zero = get(0U);
    return subtract({zero, zero}, a).result;
  }

  /** @brief 32 bits that are all like the highest one. */
  [[nodiscard]] value sign(value high) noexcept { return op(int_op::ashr, high, 31U); }
  [[nodiscard]] value is_zero(halves a) noexcept {
    const value any = op(int_op::or_, a.low, a.high);
    return test(int_cond::eq, any, 0U);
  }

  [[nodiscard]] value compare(int_cond c, halves a, halves b) noexcept {
    if (c == int_cond::eq || c == int_cond::ne) {
      const halves changed = each(int_op::xor_, a, b);
      const value any = op(int_op::or_, changed.low, changed.high);
      return test(c, any, 0U);
    }
    // All others are "less", with the operands exchanged, or the opposite of that, or both.
    const bool exchanged = c == int_cond::ugt || c == int_cond::ule || c == int_cond::sgt || c == int_cond::sle;
    const bool negated = c == int_cond::uge || c == int_cond::ule || c == int_cond::sge || c == int_cond::sle;
    if (exchanged) {
      std::swap(a, b);
    }
    if (c >= int_cond::slt) {
      // Turning the sign bits around makes the order of signed numbers that of unsigned ones.
      a.high = op(int_op::xor_, a.high, 0x80000000U);
      b.high = op(int_op::xor_, b.high, 0x80000000U);
    }
    const value less = subtract(a, b).flag;
    return negated ? opposite(less) : less;
  }

  [[nodiscard]] halves multiply(halves a, halves b) noexcept {
    const value low = op(int_op::mul, a.low, b.low);
    const value carried = op(int_op::umulh, a.low, b.low);
    const value one = op(int_op::mul, a.low, b.high);
    const value other = op(int_op::mul, a.high, b.low);
    const value sum = op(int_op::add, carried, one);
    const value high = op(int_op::add, sum, other);
    return {low, high};
  }

  /** @brief All 64 bits of the product of two halves. */
  [[nodiscard]] halves full_product(value a, value b) noexcept {
    const value low = op(int_op::mul, a, b);
    const value high = op(int_op::umulh, a, b);
    return {low, high};
  }
  /** @brief The upper 64 of the 128 bits of the product. */
  [[nodiscard]] halves upper_product(halves a, halves b, bool is_signed) noexcept {
    const value zero = get(0U);
    const value lowest = op(int_op::umulh, a.low, b.low);
    const halves one = full_product(a.low, b.high);
    const halves other = full_product(a.high, b.low);
    const halves top = full_product(a.high, b.high);
    // Bits 32 to 95. The first sum fits; the carry of the second belongs to bit 96.
    const halves first = add(one, {lowest, zero}).result;
    const with_flag middle = add(first, other);
    const value carry = zext(type::i32, middle.flag);
    const halves product = add(top, {middle.result.high, carry}).result;
    if (!is_signed) {
      return product;
    }
    // Read as signed, a negative factor is less by 2^64.
    const value a_sign = sign(a.high);
    const value b_sign = sign(b.high);
    const halves less_b = each(int_op::and_, b, {a_sign, a_sign});
    const halves less_a = each(int_op::and_, a, {b_sign, b_sign});
    const halves part = subtract(product, less_b).result;
    return subtract(part, less_a).result;
  }

  [[nodiscard]] with_flag overflows(overflow_op o, halves a, halves b) noexcept {
    if (o == overflow_op::sadd || o == overflow_op::ssub) {
      const bool adds = o == overflow_op::sadd;
      const halves r = adds ? add(a, b).result : subtract(a, b).result;
      // The result does not have the sign of a, though b cannot explain that.
      const value changed = op(int_op::xor_, a.high, r.high);
      const value other = adds ? op(int_op::xor_, b.high, r.high) : op(int_op::xor_, a.high, b.high);
      const value both = op(int_op::and_, changed, other);
      const value flag = test(int_cond::slt, both, 0U);
      return {r, flag};
    }
    const bool is_signed = o == overflow_op::smul;
    const halves r = multiply(a, b);
    const halves upper = upper_product(a, b, is_signed);
    const value expected = is_signed ? sign(r.high) : get(0U);
    const value flag = compare(int_cond::ne, upper, {expected, expected});
    return {r, flag};
  }

  /** @brief @p n is the lower half of the amount; the rest does not matter. */
  [[nodiscard]] halves shift(int_op o, halves a, value n) noexcept {
    const value bit = op(int_op::and_, n, 32U);
    const value far = test(int_cond::ne, bit, 0U);
    const value rest = op(int_op::xor_, n, 31U); // amounts are taken modulo 32
    const bool left = o == int_op::shl || o == int_op::rotl;
    if (o == int_op::rotl || o == int_op::rotr) {
      const halves turned = choose(far, {a.high, a.low}, a);
      const value low = funnel(left, turned.low, turned.high, n, rest);
      const value high = funnel(left, turned.high, turned.low, n, rest);
      return {low, high};
    }
    if (left) {
      const value low = op(o, a.low, n);
      const value high = funnel(true, a.high, a.low, n, rest);
      const value zero = get(0U);
      return choose(far, {zero, low}, {low, high});
    }
    const value high = op(o, a.high, n);
    const value low = funnel(false, a.low, a.high, n, rest);
    const value above = o == int_op::ashr ? sign(a.high) : get(0U);
    return choose(far, {high, above}, {low, high});
  }
  /** @brief The same for a constant less than 64. */
  [[nodiscard]] halves shift(int_op o, halves a, std::uint32_t n) noexcept {
    const bool left = o == int_op::shl || o == int_op::rotl;
    const bool turns = o == int_op::rotl || o == int_op::rotr;
    if (n >= 32U) {
      const value filled = turns ? value{} : o == int_op::ashr ? sign(a.high) : get(0U);
      a = turns ? halves{a.high, a.low} : left ? halves{filled, a.low} : halves{a.high, filled};
      n -= 32U;
    }
    if (n == 0U) {
      return a;
    }
    const value low = turns || !left ? join(left, a.low, a.high, n) : op(o, a.low, n);
    const value high = turns || left ? join(left, a.high, a.low, n) : op(o, a.high, n);
    return {low, high};
  }

  [[nodiscard]] halves unary_long(int_unary_op o, halves a) noexcept {
    if (o == int_unary_op::neg) {
      return negative(a);
    }
    if (o == int_unary_op::not_ || o == int_unary_op::bswap) {
      const value low = unary(o, a.low);
      const value high = unary(o, a.high);
      return o == int_unary_op::not_ ? halves{low, high} : halves{high, low};
    }
    const value zero = get(0U);
    if (o == int_unary_op::popcnt) {
      const value low = unary(o, a.low);
      const value high = unary(o, a.high);
      const value sum = op(int_op::add, low, high);
      return {sum, zero};
    }
    const bool from_top = o == int_unary_op::clz;
    const value first = from_top ? a.high : a.low;
    const value second = from_top ? a.low : a.high;
    const value nothing = test(int_cond::eq, first, 0U);
    const value near = unary(o, first);
    const value after = unary(o, second);
    const value beyond = op(int_op::add, after, 32U);
    const value found = select(nothing, beyond, near);
    return {found, zero};
  }

private:
  /** @brief @p stays shifted by @p n, with what that moves out of @p comes. @p rest is 31 - n, for n of 0 too. */
  [[nodiscard]] value funnel(bool left, value stays, value comes, value n, value rest) noexcept {
    const value moved = op(left ? int_op::shl : int_op::lshr, stays, n);
    const value most = op(left ? int_op::lshr : int_op::shl, comes, 1U);
    const value other = op(left ? int_op::lshr : int_op::shl, most, rest);
    return op(int_op::or_, moved, other);
  }
  /** @brief The same for a constant from 1 to 31. */
  [[nodiscard]] value join(bool left, value stays, value comes, std::uint32_t n) noexcept {
    const value moved = op(left ? int_op::shl : int_op::lshr, stays, n);
    const value other = op(left ? int_op::lshr : int_op::shl, comes, 32U - n);
    return op(int_op::or_, moved, other);
  }
};

/** @brief `(a, b) -> (a / b, a % b)`, with the results that `int_op` has for division by 0. */
inline void build_unsigned_division(long_builder &b) noexcept {
  const halves x{b.parameter(0), b.parameter(1)};
  const halves y{b.parameter(2), b.parameter(3)};
  const value zero = b.get(0U);
  // A round of the loop has the bits of x that are left, with those of the quotient behind; the rest so far; and the
  // number of rounds to do.
  reloco::array<type, 5> state{};
  state.fill(type::i32);
  const block short_ = b.add_block();
  const block long_ = b.add_block();
  const block loop = b.add_block(block_kind::normal, state);
  const block done = b.add_block();

  // Two short numbers are the usual case. Not if y is 0, for which the quotient has 64 bits.
  const value uppers = b.op(int_op::or_, x.high, y.high);
  const value is_long = b.test(int_cond::ne, uppers, 0U);
  const value by_zero = b.test(int_cond::eq, y.low, 0U);
  const value needs_loop = b.integer(int_op::or_, is_long, by_zero);
  b.br_if(needs_loop, long_, {}, short_, {});
  b.switch_to(short_);
  const value quotient = b.op(int_op::udiv, x.low, y.low);
  const value remainder = b.op(int_op::urem, x.low, y.low);
  b.ret({quotient, zero, remainder, zero});

  b.switch_to(long_);
  // Zeros at the top of x give zeros in the quotient, except by 0, when it is all ones. At least one round is needed.
  const halves zeros = b.unary_long(int_unary_op::clz, x);
  const value most = b.op(int_op::umin, zeros.low, 63U);
  const value nothing = b.is_zero(y);
  const value skipped = b.select(nothing, zero, most);
  const halves start = b.shift(int_op::shl, x, skipped);
  const value rounds = b.op(int_op::sub, 64U, skipped);
  b.br(loop, {start.low, start.high, zero, zero, rounds});

  b.switch_to(loop);
  const halves bits{b.parameter(loop, 0), b.parameter(loop, 1)};
  const halves rest{b.parameter(loop, 2), b.parameter(loop, 3)};
  // Shift all 128 bits by adding them to themselves. The rest has at most one bit per round, so none is lost.
  const long_builder::with_flag bits_2 = b.add(bits, bits);
  const halves rest_2 = b.add(rest, rest, bits_2.flag).result;
  const long_builder::with_flag less = b.subtract(rest_2, y);
  const value fits = b.opposite(less.flag);
  const halves next = b.choose(fits, less.result, rest_2);
  const value bit = b.zext(type::i32, fits);
  const value low = b.op(int_op::or_, bits_2.result.low, bit);
  const value count = b.op(int_op::sub, b.parameter(loop, 4), 1U);
  const value more = b.test(int_cond::ne, count, 0U);
  b.br_if(more, loop, {low, bits_2.result.high, next.low, next.high, count}, done, {});
  b.switch_to(done);
  b.ret({low, bits_2.result.high, next.low, next.high});
}

inline void build_signed_division(long_builder &b, symbol divide) noexcept {
  const halves x{b.parameter(0), b.parameter(1)};
  const halves y{b.parameter(2), b.parameter(3)};
  const value x_negative = b.test(int_cond::slt, x.high, 0U);
  const value y_negative = b.test(int_cond::slt, y.high, 0U);
  const halves minus_x = b.negative(x);
  const halves minus_y = b.negative(y);
  const halves x_size = b.choose(x_negative, minus_x, x);
  const halves y_size = b.choose(y_negative, minus_y, y);
  const value first = b.call(divide, {x_size.low, x_size.high, y_size.low, y_size.high});
  const halves quotient{first, builder::result(first, 1)};
  const halves rest{builder::result(first, 2), builder::result(first, 3)};
  // By 0, the quotient is -1, whatever the signs are.
  const value differ = b.integer(int_op::xor_, x_negative, y_negative);
  const value by_zero = b.is_zero(y);
  const value divides = b.opposite(by_zero);
  const value turns = b.integer(int_op::and_, differ, divides);
  const halves minus_quotient = b.negative(quotient);
  const halves minus_rest = b.negative(rest);
  const halves q = b.choose(turns, minus_quotient, quotient);
  const halves r = b.choose(x_negative, minus_rest, rest);
  b.ret({q.low, q.high, r.low, r.high});
}

/** @brief Writes one function again, into another module. */
class RELOCO_OWNER long_function {
public:
  long_function(const module &from RELOCO_LIFETIMEBOUND, const function &f RELOCO_LIFETIMEBOUND,
                module &to RELOCO_LIFETIMEBOUND, long_helpers helpers, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND,
                bool big_endian) noexcept
      : from_(from), f_(f), b_(to, f.self()), helpers_(helpers), alloc_(alloc), values_(alloc), blocks_(alloc),
        list_(alloc), other_list_(alloc), new_blocks_(alloc), big_endian_(big_endian) {}

  [[nodiscard]] reloco::expected<void, problem> try_write() noexcept {
    dominators tree(alloc_);
    if (!tree.try_compute(f_) || !values_.try_resize(f_.values().size(), halves{}) || !add_blocks()) {
      return reloco::unexpected(no_memory());
    }
    for (const std::uint32_t b : tree.layout()) {
      write_block(b);
    }
    for (std::uint32_t b = 0; b < f_.blocks().size(); ++b) {
      if (f_.blocks()[b].kind != block_kind::normal && blocks_[b].valid()) {
        write_block(b);
      }
    }
    if (failed_) {
      return reloco::unexpected(no_memory());
    }
    if (refused_) {
      return reloco::unexpected(problem{reloco::error::unsupported_operation,
                                        "an atomic access of i64 needs a target with 64 bits", refused_in_, none});
    }
    return b_.finish();
  }

  [[nodiscard]] static problem no_memory() noexcept {
    return problem{reloco::error::allocation_failed, "out of memory", handle<void>::none, handle<void>::none};
  }

private:
  static constexpr std::uint32_t none = handle<void>::none;
  using words = reloco::span<const std::uint32_t>;

  void check(const reloco::result<void> &r) noexcept { failed_ = failed_ || !r; }

  [[nodiscard]] static bool holds_long(reloco::span<const type> all) noexcept {
    for (const type t : all) {
      if (t == type::i64) {
        return true;
      }
    }
    return false;
  }
  /** @brief A slow block that gives an `i64` is only written where it is used. */
  [[nodiscard]] bool add_blocks() noexcept {
    for (std::uint32_t i = 0; i < f_.blocks().size(); ++i) {
      const block_info info = f_.blocks()[i];
      block made{0};
      if (i > 0U) {
        reloco::vector<type> parameters(alloc_);
        const reloco::span<const type> results = from_.results(info.shape);
        if (info.kind == block_kind::slow && holds_long(results)) {
          made = block{};
        } else {
          for (const type t : from_.parameters(info.shape)) {
            if (!try_add_type(parameters, t)) {
              return false;
            }
          }
          made = b_.add_block(info.kind, parameters, results);
        }
      }
      if (!blocks_.try_push_back(made)) {
        return false;
      }
    }
    return true;
  }

public:
  [[nodiscard]] static reloco::result<void> try_add_type(reloco::vector<type> &to, type t) noexcept {
    if (t != type::i64) {
      return to.try_push_back(t);
    }
    RELOCO_RETURN_IF_ERROR(to.try_push_back(type::i32));
    return to.try_push_back(type::i32);
  }

private:
  // --- Values ---

  [[nodiscard]] type type_of(std::uint32_t v) const noexcept { return f_.values()[v].of; }
  [[nodiscard]] halves get(std::uint32_t v) noexcept {
    const value_info info = f_.values()[v];
    if (info.kind != value_kind::constant) {
      return values_[v];
    }
    const std::uint64_t bits = f_.constants()[info.definition];
    if (info.of != type::i64) {
      return {b_.constant(info.of, bits), value{}};
    }
    const value low = b_.constant(type::i32, bits & 0xFFFFFFFFU);
    const value high = b_.constant(type::i32, bits >> 32U);
    return {low, high};
  }
  [[nodiscard]] value low(std::uint32_t v) noexcept { return get(v).low; }
  void set(const instruction &in, std::uint32_t i, halves to) noexcept {
    values_[std::size_t{in.first_result} + i] = to;
  }

  void bind_parameters(std::uint32_t b) noexcept {
    const block_info info = f_.blocks()[b];
    std::uint32_t at = 0;
    for (std::uint32_t i = 0; i < info.shape.parameter_count; ++i) {
      const std::uint32_t v = info.first_parameter + i;
      const value first = b_.parameter(blocks_[b], at++);
      const value second = type_of(v) == type::i64 ? b_.parameter(blocks_[b], at++) : value{};
      values_[v] = halves{first, second};
    }
  }

  /** @brief `list_` becomes the halves of all of @p given. */
  void collect(words given) noexcept {
    list_.clear();
    for (const std::uint32_t v : given) {
      const halves h = get(v);
      const auto added = list_.try_push_back(h.low);
      check(added);
      if (h.high.valid()) {
        const auto more = list_.try_push_back(h.high);
        check(more);
      }
    }
  }
  /** @brief The arguments of the target at @p at. */
  [[nodiscard]] static words arguments(words all RELOCO_LIFETIMEBOUND, std::size_t at) noexcept {
    const words target = all.subspan(at);
    return target.subspan(2, target[1]);
  }

  // --- Blocks ---

  void write_block(std::uint32_t b) noexcept {
    b_.switch_to(blocks_[b]);
    bind_parameters(b);
    source_ = none;
    write_body(b);
  }
  void write_body(std::uint32_t b) noexcept {
    for (std::uint32_t i = f_.blocks()[b].first; i != none && !failed_ && b_.ok(); i = f_.instructions()[i].next) {
      const instruction in = f_.instructions()[i];
      write(in, f_.operands(in));
    }
  }

  /**
   * @brief Goes on in one of two new blocks: @p condition leads to the current one after this, and otherwise the slow
   * block at @p target of @p all is done, and then goes to the returned one.
   */
  [[nodiscard]] block split(value condition, words all, std::size_t target, bool gives) noexcept {
    const reloco::array<type, 2> pair{{type::i32, type::i32}};
    const block fast = b_.add_block();
    const block slow = b_.add_block();
    const block after = gives ? b_.add_block(block_kind::normal, pair) : b_.add_block();
    b_.br_if(condition, fast, {}, slow, {});
    b_.switch_to(slow);
    const std::uint32_t body = all[target];
    const words given = arguments(all, target);
    for (std::uint32_t i = 0; i < given.size(); ++i) {
      const halves h = get(given[i]);
      values_[std::size_t{f_.blocks()[body].first_parameter} + i] = h;
    }
    const std::uint32_t before = source_;
    resume_to_ = after;
    write_body(body); // which has no such access itself
    resume_to_ = block{};
    source_ = before;
    b_.switch_to(fast);
    return after;
  }
  void go_on(block after) noexcept {
    b_.switch_to(after);
    if (source_ != none) {
      b_.source(source_);
    }
  }

  // --- Instructions ---

  void write(const instruction &in, words all) noexcept {
    switch (in.op) {
    case opcode::source:
      source_ = all[0];
      b_.source(source_);
      return;
    case opcode::load:
      return load(in, all);
    case opcode::store:
      return store(in, all);
    case opcode::atomic_load:
    case opcode::atomic_store:
    case opcode::atomic_rmw:
    case opcode::atomic_cmpxchg:
      return atomic(in, all);
    case opcode::fence:
      return b_.fence(order_of(in));
    case opcode::detour:
      return detour(in, all);
    case opcode::ptrtoint: {
      const value pointer = low(all[0]);
      const bool is_long = in.of == type::i64;
      const value number = b_.ptrtoint(is_long ? type::i32 : in.of, pointer);
      const value above = is_long ? b_.get(0U) : value{};
      return set(in, 0, {number, above});
    }
    case opcode::inttoptr: {
      const value number = low(all[0]);
      const value pointer = b_.inttoptr(number);
      return set(in, 0, {pointer, value{}});
    }
    case opcode::stack_slot: {
      const value slot = b_.stack_slot(all[0], all[1]);
      return set(in, 0, {slot, value{}});
    }
    case opcode::ptradd: {
      const value base = low(all[0]);
      const value index = low(all[1]);
      const value sum = b_.ptradd(base, index);
      return set(in, 0, {sum, value{}});
    }
    case opcode::ptradd_s: {
      const value base = low(all[0]);
      const value index = low(all[1]);
      const value sum = b_.ptradd_s(base, index);
      return set(in, 0, {sum, value{}});
    }
    case opcode::zext:
    case opcode::sext:
    case opcode::trunc:
      return convert(in, all[0]);
    case opcode::call:
    case opcode::call_indirect:
    case opcode::tail_call:
    case opcode::tail_call_indirect:
      return call(in, all);
    case opcode::guard: {
      const value condition = low(all[0]);
      collect(arguments(all, 1));
      return b_.guard(condition, blocks_[all[1]], reloco::span<const value>(list_));
    }
    case opcode::br:
      collect(arguments(all, 0));
      return b_.br(blocks_[all[0]], reloco::span<const value>(list_));
    case opcode::br_if:
      return branch(all);
    case opcode::switch_:
      return in.of == type::i64 ? switch_long(all) : switch_short(all);
    case opcode::ret:
      collect(all);
      return b_.ret(reloco::span<const value>(list_));
    case opcode::resume:
      collect(all);
      if (resume_to_.valid()) {
        return b_.br(resume_to_, reloco::span<const value>(list_));
      }
      return b_.resume(reloco::span<const value>(list_));
    case opcode::trap:
      return b_.trap();
    default:
      return in.of == type::i64 ? wide(in, all) : narrow(in, all);
    }
  }

  /** @brief An operation on values that need not change. */
  void narrow(const instruction &in, words all) noexcept {
    const value a = low(all[0]);
    const value b = all.size() > 1U ? low(all[1]) : value{};
    const value c = all.size() > 2U ? low(all[2]) : value{};
    switch (in.op) {
    case opcode::integer: {
      const value made = b_.integer(static_cast<int_op>(in.sub), a, b);
      return set(in, 0, {made, value{}});
    }
    case opcode::unary: {
      const value made = b_.unary(static_cast<int_unary_op>(in.sub), a);
      return set(in, 0, {made, value{}});
    }
    case opcode::icmp: {
      const value made = b_.icmp(static_cast<int_cond>(in.sub), a, b);
      return set(in, 0, {made, value{}});
    }
    case opcode::select: {
      const value made = b_.select(a, b, c);
      return set(in, 0, {made, value{}});
    }
    default:
      break;
    }
    const value_pair two = in.op == opcode::overflow    ? b_.overflow(static_cast<overflow_op>(in.sub), a, b)
                           : in.op == opcode::add_carry ? b_.add_carry(a, b, c)
                                                        : b_.sub_borrow(a, b, c);
    set(in, 0, {two.first, value{}});
    set(in, 1, {two.second, value{}});
  }

  void wide(const instruction &in, words all) noexcept {
    const halves a = get(all[0]);
    const halves b = all.size() > 1U ? get(all[1]) : halves{};
    const halves c = all.size() > 2U ? get(all[2]) : halves{};
    switch (in.op) {
    case opcode::integer:
      return integer(in, a, b, all[1]);
    case opcode::unary: {
      const halves made = b_.unary_long(static_cast<int_unary_op>(in.sub), a);
      return set(in, 0, made);
    }
    case opcode::icmp: {
      const value made = b_.compare(static_cast<int_cond>(in.sub), a, b);
      return set(in, 0, {made, value{}});
    }
    case opcode::select: {
      const halves made = b_.choose(a.low, b, c);
      return set(in, 0, made);
    }
    default:
      break;
    }
    const long_builder::with_flag r = in.op == opcode::overflow ? b_.overflows(static_cast<overflow_op>(in.sub), a, b)
                                      : in.op == opcode::add_carry ? b_.add(a, b, c.low)
                                                                   : b_.subtract(a, b, c.low);
    set(in, 0, r.result);
    set(in, 1, {r.flag, value{}});
  }

  void integer(const instruction &in, halves a, halves b, std::uint32_t second) noexcept {
    const halves made = integer(static_cast<int_op>(in.sub), a, b, second);
    set(in, 0, made);
  }
  [[nodiscard]] halves integer(int_op op, halves a, halves b, std::uint32_t second) noexcept {
    switch (op) {
    case int_op::add:
      return b_.add(a, b).result;
    case int_op::sub:
      return b_.subtract(a, b).result;
    case int_op::mul:
      return b_.multiply(a, b);
    case int_op::umulh:
    case int_op::smulh:
      return b_.upper_product(a, b, op == int_op::smulh);
    case int_op::udiv:
    case int_op::sdiv:
    case int_op::urem:
    case int_op::srem: {
      const bool is_signed = op == int_op::sdiv || op == int_op::srem;
      const bool rest = op == int_op::urem || op == int_op::srem;
      const value first = b_.call(is_signed ? helpers_.signed_ : helpers_.unsigned_, {a.low, a.high, b.low, b.high});
      return {builder::result(first, rest ? 2U : 0U), builder::result(first, rest ? 3U : 1U)};
    }
    case int_op::and_:
    case int_op::or_:
    case int_op::xor_:
      return b_.each(op, a, b);
    case int_op::shl:
    case int_op::lshr:
    case int_op::ashr:
    case int_op::rotl:
    case int_op::rotr: {
      const value_info amount = f_.values()[second];
      if (amount.kind == value_kind::constant) {
        return b_.shift(op, a, static_cast<std::uint32_t>(f_.constants()[amount.definition] % 64U));
      }
      return b_.shift(op, a, b.low);
    }
    case int_op::umin:
    case int_op::umax:
    case int_op::smin:
    case int_op::smax: {
      const bool is_signed = op == int_op::smin || op == int_op::smax;
      const bool least = op == int_op::umin || op == int_op::smin;
      const value less = b_.compare(is_signed ? int_cond::slt : int_cond::ult, a, b);
      return least ? b_.choose(less, a, b) : b_.choose(less, b, a);
    }
    }
    return {};
  }

  void convert(const instruction &in, std::uint32_t operand) noexcept {
    const type from = type_of(operand);
    const halves a = get(operand);
    if (in.op == opcode::trunc) {
      const value made = in.of == type::i32 ? a.low : b_.trunc(in.of, a.low);
      return set(in, 0, {made, value{}});
    }
    const bool is_signed = in.op == opcode::sext;
    const type to = in.of == type::i64 ? type::i32 : in.of;
    const value first = from == to ? a.low : is_signed ? b_.sext(to, a.low) : b_.zext(to, a.low);
    if (in.of != type::i64) {
      return set(in, 0, {first, value{}});
    }
    const value above = is_signed ? b_.sign(first) : b_.get(0U);
    set(in, 0, {first, above});
  }

  // --- Memory ---

  struct both_places {
    address low{};
    address high{};
    bool high_first = false;
  };
  [[nodiscard]] both_places places(const instruction &in, address at) noexcept {
    address next = at;
    if (at.offset > INT32_MAX - 4) {
      const value four = b_.get(4U);
      next.base = b_.ptradd(at.base, four);
    } else {
      next.offset += 4;
    }
    const bool big = in.flags.contains(attribute::big) || (big_endian_ && !in.flags.contains(attribute::little));
    return big ? both_places{next, at, true} : both_places{at, next, false};
  }
  [[nodiscard]] address place(const instruction &in, words all, std::size_t pointer) noexcept {
    attributes flags = in.flags;
    flags.remove(attribute::has_slow);
    const value base = low(all[pointer]);
    return address{region{all[0]}, base, static_cast<std::int32_t>(all[1]), flags};
  }

  void load(const instruction &in, words all) noexcept {
    const bool has_slow = in.flags.contains(attribute::has_slow);
    const address at = place(in, all, 2);
    if (in.of != type::i64) {
      if (!has_slow) {
        const value loaded = b_.load(in.of, at);
        return set(in, 0, {loaded, value{}});
      }
      const value fast = low(all[3]);
      collect(arguments(all, 4));
      const value given = b_.load(in.of, at, fast, blocks_[all[4]], reloco::span<const value>(list_));
      return set(in, 0, {given, value{}});
    }
    if (!has_slow) {
      const halves loaded = load_both(in, at);
      return set(in, 0, loaded);
    }
    const value fast = low(all[3]);
    const block after = split(fast, all, 4, true);
    const halves loaded = load_both(in, at);
    b_.br(after, {loaded.low, loaded.high});
    go_on(after);
    set(in, 0, {b_.parameter(after, 0), b_.parameter(after, 1)});
  }
  [[nodiscard]] halves load_both(const instruction &in, const address &at) noexcept {
    const both_places p = places(in, at);
    if (p.high_first) {
      const value high = b_.load(type::i32, p.high);
      const value low = b_.load(type::i32, p.low);
      return {low, high};
    }
    const value low = b_.load(type::i32, p.low);
    const value high = b_.load(type::i32, p.high);
    return {low, high};
  }

  void store(const instruction &in, words all) noexcept {
    const bool has_slow = in.flags.contains(attribute::has_slow);
    const address at = place(in, all, 3);
    const halves what = get(all[2]);
    const value fast = has_slow ? low(all[4]) : value{};
    if (in.of != type::i64) {
      if (!has_slow) {
        return b_.store(what.low, at);
      }
      collect(arguments(all, 5));
      return b_.store(what.low, at, fast, blocks_[all[5]], reloco::span<const value>(list_));
    }
    const block after = has_slow ? split(fast, all, 5, false) : block{};
    const both_places p = places(in, at);
    b_.store(p.high_first ? what.high : what.low, p.high_first ? p.high : p.low);
    b_.store(p.high_first ? what.low : what.high, p.high_first ? p.low : p.high);
    if (has_slow) {
      b_.br(after);
      go_on(after);
    }
  }

  /** @brief Two halves cannot be accessed at once, so there is nothing for an `i64`. */
  void atomic(const instruction &in, words all) noexcept {
    if (in.of == type::i64) {
      refused_ = true;
      refused_in_ = in.parent;
      return;
    }
    const std::uint32_t pointer = pointer_operand(in.op);
    address at;
    at.where = region{all[0]};
    at.offset = static_cast<std::int32_t>(all[1]);
    at.base = low(all[pointer]);
    const value a = low(all[pointer > 2U ? 2U : pointer]);
    const value b = low(all[pointer > 3U ? 3U : pointer]);
    const memory_order order = order_of(in);
    value first;
    value second;
    if (!in.flags.contains(attribute::has_slow)) {
      if (in.op == opcode::atomic_load) {
        first = b_.atomic_load(in.of, at, order);
      } else if (in.op == opcode::atomic_store) {
        b_.atomic_store(a, at, order);
      } else if (in.op == opcode::atomic_rmw) {
        first = b_.atomic_rmw(atomic_op_of(in), a, at, order);
      } else {
        const value_pair both = b_.atomic_cmpxchg(a, b, at, order);
        first = both.first;
        second = both.second;
      }
    } else {
      const value fast = low(all[pointer + 1U]);
      const block slow = blocks_[all[pointer + 2U]];
      collect(arguments(all, pointer + 2U));
      const reloco::span<const value> given(list_);
      if (in.op == opcode::atomic_load) {
        first = b_.atomic_load(in.of, at, order, fast, slow, given);
      } else if (in.op == opcode::atomic_store) {
        b_.atomic_store(a, at, order, fast, slow, given);
      } else if (in.op == opcode::atomic_rmw) {
        first = b_.atomic_rmw(atomic_op_of(in), a, at, order, fast, slow, given);
      } else {
        const value_pair both = b_.atomic_cmpxchg(a, b, at, order, fast, slow, given);
        first = both.first;
        second = both.second;
      }
    }
    if (in.result_count > 0U) {
      set(in, 0, {first, value{}});
    }
    if (in.result_count > 1U) {
      set(in, 1, {second, value{}});
    }
  }

  void detour(const instruction &in, words all) noexcept {
    const value condition = low(all[0]);
    const halves fast = get(all[1]);
    if (in.of != type::i64) {
      collect(arguments(all, 2));
      const value given = b_.detour(condition, fast.low, blocks_[all[2]], reloco::span<const value>(list_));
      return set(in, 0, {given, value{}});
    }
    const block after = split(condition, all, 2, true);
    b_.br(after, {fast.low, fast.high});
    go_on(after);
    set(in, 0, {b_.parameter(after, 0), b_.parameter(after, 1)});
  }

  // --- Control ---

  void call(const instruction &in, words all) noexcept {
    collect(all.subspan(1));
    const symbol callee{all[0]};
    // The address of an indirect call is the last in the list, and has one half.
    reloco::span<const value> given(list_);
    const bool indirect = is_indirect(in.op) && !given.empty();
    const value address = indirect ? given[given.size() - 1U] : value{};
    given = given.subspan(0, given.size() - (indirect ? 1U : 0U));
    if (is_tail_call(in.op)) {
      return indirect ? b_.tail_call_indirect(callee, address, given) : b_.tail_call(callee, given);
    }
    const value first = indirect ? b_.call_indirect(callee, address, given) : b_.call(callee, given);
    std::uint32_t at = 0;
    for (std::uint32_t i = 0; i < in.result_count; ++i) {
      const bool is_long = type_of(in.first_result + i) == type::i64;
      const value one = builder::result(first, at++);
      const value other = is_long ? builder::result(first, at++) : value{};
      set(in, i, {one, other});
    }
  }

  void branch(words all) noexcept {
    const std::size_t second = std::size_t{all[2]} + 3U;
    const value condition = low(all[0]);
    collect(arguments(all, second));
    std::swap(list_, other_list_);
    collect(arguments(all, 1));
    b_.br_if(condition, blocks_[all[1]], reloco::span<const value>(list_), blocks_[all[second]],
             reloco::span<const value>(other_list_));
  }

  void switch_short(words all) noexcept {
    const value v = low(all[0]);
    collect(arguments(all, 1));
    b_.begin_switch(v, blocks_[all[1]], reloco::span<const value>(list_));
    for (std::size_t at = next_case(all, 1); at < all.size(); at = next_case(all, at)) {
      collect(arguments(all, at));
      b_.add_case(case_number(all, at), blocks_[all[at]], reloco::span<const value>(list_));
    }
    b_.end_switch();
  }

  /** @brief By the upper half, and then in a block for each of these by the lower. */
  void switch_long(words all) noexcept {
    const halves v = get(all[0]);
    const auto upper = [&](std::size_t at) noexcept { return case_number(all, at) >> 32U; };
    const std::size_t first = next_case(all, 1);
    collect(arguments(all, 1));
    std::swap(list_, other_list_);
    new_blocks_.clear();
    std::uint64_t before = 0;
    for (std::size_t at = first; at < all.size(); at = next_case(all, at)) {
      if (at == first || upper(at) != before) {
        const block b = b_.add_block();
        const auto added = new_blocks_.try_push_back(b);
        check(added);
        before = upper(at);
      }
    }
    b_.begin_switch(v.high, blocks_[all[1]], reloco::span<const value>(other_list_));
    std::size_t made = 0;
    for (std::size_t at = first; at < all.size() && !failed_; at = next_case(all, at)) {
      if (at == first || upper(at) != before) {
        b_.add_case(upper(at), new_blocks_[made++]);
        before = upper(at);
      }
    }
    b_.end_switch();
    made = 0;
    for (std::size_t at = first; at < all.size() && !failed_; at = next_case(all, at)) {
      if (at == first || upper(at) != before) {
        if (at != first) {
          b_.end_switch();
        }
        b_.switch_to(new_blocks_[made++]);
        b_.begin_switch(v.low, blocks_[all[1]], reloco::span<const value>(other_list_));
        before = upper(at);
      }
      collect(arguments(all, at));
      b_.add_case(case_number(all, at) & 0xFFFFFFFFU, blocks_[all[at]], reloco::span<const value>(list_));
    }
    if (first < all.size()) {
      b_.end_switch();
    }
  }

  const module &from_;
  const function &f_;
  long_builder b_;
  long_helpers helpers_;
  reloco::allocator_ref alloc_;
  reloco::vector<halves> values_; ///< By value of `f_`: what it has become.
  reloco::vector<block> blocks_;  ///< By block of `f_`: where it starts.
  reloco::vector<value> list_;
  reloco::vector<value> other_list_;
  reloco::vector<block> new_blocks_; ///< For the lower halves of a `switch_`.
  block resume_to_{};                ///< Where the slow block that is being copied comes back to.
  std::uint32_t source_ = none;      ///< The position in effect.
  bool big_endian_ = false;
  bool refused_ = false;            ///< There is something that this cannot do.
  std::uint32_t refused_in_ = none; ///< The block where that is.
  bool failed_ = false;
};

class long_lowering {
public:
  [[nodiscard]] static reloco::expected<module, problem> try_lower(const module &m,
                                                                   reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND,
                                                                   const lowering_options &options) noexcept {
    auto made = module::try_create(alloc, m.written_for(), m.groups(), m.most());
    if (!made) {
      return reloco::unexpected(long_function::no_memory());
    }
    ir::module to = std::move(made).value(); // without `ir::`, this would be a declaration of C++20
    if (const auto added = try_declare(m, to, alloc); !added) {
      return reloco::unexpected(problem{added.error(), "the symbols of the module without i64", none, none});
    }
    long_helpers helpers;
    if (const auto added = try_add_helpers(m, to, helpers); !added) {
      return reloco::unexpected(problem{added.error(), "the functions that divide", none, none});
    }
    for (const function &f : m.functions()) {
      long_function one(m, f, to, helpers, alloc, options.big_endian);
      if (const auto done = one.try_write(); !done) {
        return reloco::unexpected(done.error());
      }
    }
    return to;
  }

private:
  static constexpr std::uint32_t none = handle<void>::none;

  [[nodiscard]] static reloco::result<void> try_declare(const module &m, module &to,
                                                        reloco::allocator_ref alloc) noexcept {
    for (const region_info &r : m.regions()) {
      const region added = RELOCO_TRY(to.try_add_region(m.name(r), r.kind));
      static_cast<void>(added);
    }
    for (const symbol_info &s : m.symbols()) {
      reloco::vector<type> parameters(alloc);
      reloco::vector<type> results(alloc);
      for (const type t : m.parameters(s.shape)) {
        RELOCO_RETURN_IF_ERROR(long_function::try_add_type(parameters, t));
      }
      for (const type t : m.results(s.shape)) {
        RELOCO_RETURN_IF_ERROR(long_function::try_add_type(results, t));
      }
      if (s.kind == symbol_kind::link) {
        const symbol link = RELOCO_TRY(to.try_add_link(m.name(s), symbol{s.body}));
        static_cast<void>(link);
        continue;
      }
      const symbol added = s.kind == symbol_kind::external
                               ? RELOCO_TRY(to.try_add_external(m.name(s), parameters, results, s.touches))
                               : RELOCO_TRY(to.try_add_function(m.name(s), parameters, results, s.kind));
      to.symbols_[added.index].touches = s.touches;
    }
    return {};
  }

  /** @brief Those that some division of `i64` needs. */
  [[nodiscard]] static reloco::result<void> try_add_helpers(const module &m, module &to, long_helpers &made) noexcept {
    bool any = false;
    bool any_signed = false;
    for (const function &f : m.functions()) {
      for (const instruction &in : f.instructions()) {
        const auto op = static_cast<int_op>(in.sub);
        if (in.op == opcode::integer && in.of == type::i64) {
          const bool is_signed = op == int_op::sdiv || op == int_op::srem;
          any_signed = any_signed || is_signed;
          any = any || is_signed || op == int_op::udiv || op == int_op::urem;
        }
      }
    }
    const reloco::array<type, 4> four{{type::i32, type::i32, type::i32, type::i32}};
    if (any) {
      made.unsigned_ = RELOCO_TRY(to.try_add_function("microjit.udivrem64", four, four));
      to.symbols_[made.unsigned_.index].touches = effects{0, 0};
      long_builder b(to, made.unsigned_);
      build_unsigned_division(b);
      if (const auto done = b.finish(); !done) {
        return reloco::unexpected(done.error().code);
      }
    }
    if (any_signed) {
      made.signed_ = RELOCO_TRY(to.try_add_function("microjit.sdivrem64", four, four));
      to.symbols_[made.signed_.index].touches = effects{0, 0};
      long_builder b(to, made.signed_);
      build_signed_division(b, made.unsigned_);
      if (const auto done = b.finish(); !done) {
        return reloco::unexpected(done.error().code);
      }
    }
    return {};
  }
};

} // namespace detail

MICROJIT_API reloco::expected<module, problem> try_lower_long(const module &m, reloco::allocator_ref alloc,
                                                              const lowering_options &options) noexcept {
  return detail::long_lowering::try_lower(m, alloc, options);
}
