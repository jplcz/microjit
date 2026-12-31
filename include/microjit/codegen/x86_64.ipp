// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file x86_64.ipp
 * @brief Out-of-line bodies for `x86_64.hpp`, which includes this inside `namespace microjit::codegen`.
 */

namespace detail::x86 {

using arch::x86_64::alu_op;
using arch::x86_64::bit_op;
using arch::x86_64::cond;
using arch::x86_64::encoder;
using arch::x86_64::label;
using arch::x86_64::memory;
using arch::x86_64::reg;
using arch::x86_64::shift_op;
using arch::x86_64::unary_op;
using arch::x86_64::width;
using ir::opcode;
using ir::type;

inline constexpr std::uint32_t none = ir::handle<void>::none;

[[nodiscard]] constexpr std::uint8_t number(reg r) noexcept { return static_cast<std::uint8_t>(r); }
[[nodiscard]] constexpr std::uint32_t bit(reg r) noexcept { return 1U << static_cast<unsigned>(r); }

/** @brief What `[base + index * 8 + offset]`, `lea`, and `cmp` can do. */
[[nodiscard]] constexpr selection_rules what_instructions_do() noexcept {
  selection_rules rules;
  rules.free_zext = true;
  rules.indexed_access = true;
  rules.most_shift = 3;
  rules.most_sum_shift = 3;
  rules.indexed_offset = true;
  rules.compare_and_use = true;
  rules.compare_memory = true;
  return rules;
}

inline constexpr reloco::array<reg, 6> argument_registers{{reg::rdi, reg::rsi, reg::rdx, reg::rcx, reg::r8, reg::r9}};
inline constexpr reloco::array<std::uint8_t, 6> argument_numbers{
    {number(reg::rdi), number(reg::rsi), number(reg::rdx), number(reg::rcx), number(reg::r8), number(reg::r9)}};
// rax, rcx and rdx are never the home of a value: every instruction may use them.
inline constexpr register_file homes{
    bit(reg::rsi) | bit(reg::rdi) | bit(reg::r8) | bit(reg::r9) | bit(reg::r10) | bit(reg::r11),
    bit(reg::rbx) | bit(reg::rbp) | bit(reg::r12) | bit(reg::r13) | bit(reg::r14) | bit(reg::r15), argument_numbers};
/** @brief Has the address of an indirect call: takes no argument, and no function keeps it for its caller. */
inline constexpr reg call_register = reg::r11;
inline constexpr reloco::array<reg, 8> result_registers{
    {reg::rax, reg::rdx, reg::rcx, reg::rsi, reg::rdi, reg::r8, reg::r9, reg::r10}};

/** @brief The operand size for a comparison, access or operation with flags. `i1` is held as 0 or 1. */
[[nodiscard]] constexpr width width_of(type t) noexcept {
  switch (t) {
  case type::i1:
  case type::i8:
    return width::w8;
  case type::i16:
    return width::w16;
  case type::i32:
  case type::f32:
    return width::w32;
  default:
    return width::w64;
  }
}

/** @brief The size to compute with: values of 8 and 16 bits are held in 32, extended with zeros. */
[[nodiscard]] constexpr width wide(width w) noexcept { return w == width::w64 ? w : width::w32; }

[[nodiscard]] constexpr bool is_small(width w) noexcept { return w == width::w8 || w == width::w16; }

[[nodiscard]] constexpr bool fits32(std::uint64_t n) noexcept {
  return static_cast<std::uint64_t>(std::int64_t{static_cast<std::int32_t>(static_cast<std::uint32_t>(n))}) == n;
}

[[nodiscard]] constexpr std::int32_t low32(std::uint64_t n) noexcept {
  return static_cast<std::int32_t>(static_cast<std::uint32_t>(n));
}

[[nodiscard]] constexpr std::uint32_t arguments_on_stack(std::uint32_t count) noexcept {
  return count > argument_registers.size() ? count - static_cast<std::uint32_t>(argument_registers.size()) : 0U;
}

/** @brief Where the bits of a value are: a register, a word at rsp + `offset`, or a constant. */
struct place {
  enum class kind : std::uint8_t { reg, stack, constant };
  kind where = kind::constant;
  reg in = reg::rax;
  std::int32_t offset = 0;
  std::uint64_t bits = 0;

  [[nodiscard]] bool is(reg r) const noexcept { return where == kind::reg && in == r; }
  [[nodiscard]] bool same(const place &o) const noexcept {
    return where == o.where && where != kind::constant && (where == kind::reg ? in == o.in : offset == o.offset);
  }
};

[[nodiscard]] constexpr place in_register(reg r) noexcept { return place{place::kind::reg, r, 0, 0}; }
[[nodiscard]] constexpr place on_stack(std::int32_t offset) noexcept {
  return place{place::kind::stack, reg::rax, offset, 0};
}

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

/** @brief Generates the code of one function. */
class RELOCO_OWNER function_generator {
public:
  function_generator(encoder &e RELOCO_LIFETIMEBOUND, const ir::module &m RELOCO_LIFETIMEBOUND,
                     const ir::function &f RELOCO_LIFETIMEBOUND,
                     reloco::span<const label> functions RELOCO_LIFETIMEBOUND, const x86_64_options &options,
                     machine_code &out RELOCO_LIFETIMEBOUND, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : e_(e), m_(m), f_(f), functions_(functions), options_(options), out_(out), chosen_(alloc), homes_(alloc),
        blocks_(alloc), moves_(alloc), stubs_(alloc), sites_(alloc), first_site_(alloc), areas_(alloc) {}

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
    }
    if (failed_) {
      return reloco::unexpected(problem_);
    }
    return {};
  }

private:
  friend switch_writer<function_generator, label>;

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

  // --- The stack: from rsp up, arguments for calls, passed values, saved registers, two words, slots ---

  [[nodiscard]] static constexpr std::int32_t words(std::size_t count) noexcept {
    return static_cast<std::int32_t>(count * 8U);
  }
  /** @brief Values on their way to and from slow blocks. */
  [[nodiscard]] place passed(std::size_t i) const noexcept { return on_stack(words(passed_at_ + i)); }
  [[nodiscard]] place saved(std::size_t i) const noexcept { return on_stack(words(saved_at_ + i)); }
  [[nodiscard]] place slot(std::size_t i) const noexcept { return on_stack(words(slots_at_ + i)); }
  /** @brief The arguments that this function was given on the stack. */
  [[nodiscard]] place incoming(std::size_t i) const noexcept { return on_stack(frame_ + words(pushed_ + 1U + i)); }

  /** @brief Values that are moved in two steps, through the frame. */
  [[nodiscard]] static constexpr std::size_t if_many(std::size_t count) noexcept {
    return count > most_direct ? count : 0U;
  }

  /** @brief Adds the stack slots to a frame of @p words, and returns the words in all. */
  [[nodiscard]] std::size_t with_areas(std::size_t words) noexcept {
    const auto all = areas_.try_arrange(f_, words, 8U);
    if (all) {
      return all.value();
    }
    if (all.error() == reloco::error::out_of_range) {
      refuse("the function needs more stack than allowed");
    } else {
      fail(all.error(), "out of memory");
    }
    return words;
  }

  void lay_out_frame() noexcept {
    std::size_t outgoing = 0;
    std::size_t passing = 0;
    bool has_slow = false;
    bool calls = false;
    for (const ir::block_info &b : f_.blocks()) {
      const bool slow = b.kind == ir::block_kind::slow;
      has_slow = has_slow || slow;
      passing = largest(passing, slow ? largest(b.shape.parameter_count, b.shape.result_count)
                                      : if_many(b.shape.parameter_count));
    }
    for (const ir::instruction &in : f_.instructions()) {
      if (ir::is_call(in.op)) {
        calls = true;
        outgoing = largest(outgoing, arguments_on_stack(ir::argument_count(in)));
      }
      if (ir::is_call(in.op) || ir::is_tail_call(in.op)) {
        passing = largest(passing, if_many(in.operand_count));
      }
    }
    passed_at_ = outgoing;
    saved_at_ = passed_at_ + passing;
    spare_at_ = saved_at_ + (has_slow ? 17U : 0U); // 16 registers and the number of a site
    slots_at_ = spare_at_ + (homes_.slots() > 0U ? 1U : 0U);
    std::size_t size = with_areas(slots_at_ + homes_.slots());
    pushed_ = 0;
    for (std::uint32_t left = homes_.used() & homes.kept; left != 0U; left &= left - 1U) {
      ++pushed_;
    }
    if (calls || areas_.alignment() > 0U) {
      size += (size + pushed_ + 1U) % 2U; // with the return address, a multiple of 16 bytes
    }
    if (size > options_.most_frame / 8U) {
      refuse("the function needs more stack than allowed");
      return;
    }
    frame_ = words(size);
  }

  [[nodiscard]] static constexpr std::size_t largest(std::size_t a, std::size_t b) noexcept { return a < b ? b : a; }

  void prologue() noexcept {
    for (std::uint32_t left = homes_.used() & homes.kept; left != 0U; left &= left - 1U) {
      e_.push(static_cast<reg>(reloco::trailing_zeros(left)));
    }
    if (frame_ != 0) {
      e_.alu(alu_op::sub, width::w64, reg::rsp, frame_);
    }
    // Touch each page in turn, so that a stack that is too small hits its guard page.
    for (std::int32_t at = frame_ - 4096; at >= 0; at -= 4096) {
      e_.alu(alu_op::or_, width::w64, memory{reg::rsp, at}, 0);
    }
    const ir::block_info entry = f_.blocks()[0];
    if (m_.symbols()[f_.self().index].kind == ir::symbol_kind::host) {
      clear_above_arguments(entry);
    }
    for (std::uint32_t i = 0; i < entry.shape.parameter_count; ++i) {
      add_move(home(entry.first_parameter + i), i < argument_registers.size()
                                                    ? in_register(argument_registers[i])
                                                    : incoming(i - argument_registers.size()));
    }
    do_moves();
  }

  /** @brief C++ leaves anything above an argument that has fewer than 64 bits. */
  void clear_above_arguments(const ir::block_info &entry) noexcept {
    for (std::uint32_t i = 0; i < entry.shape.parameter_count; ++i) {
      const width w = width_of(f_.values()[std::size_t{entry.first_parameter} + i].of);
      if (w == width::w64) {
        continue;
      }
      if (i < argument_registers.size()) {
        e_.zero_extend(w, argument_registers[i], argument_registers[i]);
      } else {
        // The words that arguments are passed in belong to the function that is called.
        const memory at{reg::rsp, incoming(i - argument_registers.size()).offset};
        e_.load(w, reg::rax, at);
        e_.store(width::w64, at, reg::rax);
      }
    }
  }

  void epilogue() noexcept {
    if (frame_ != 0) {
      e_.alu(alu_op::add, width::w64, reg::rsp, frame_);
    }
    for (unsigned r = 16; r-- > 0U;) {
      if (((homes_.used() & homes.kept) >> r & 1U) != 0U) {
        e_.pop(static_cast<reg>(r));
      }
    }
  }

  // --- Values ---

  /** @brief Where @p v is. If it is absorbed, it must be a `zext`, which is where its operand is. */
  [[nodiscard]] place home(std::uint32_t v) const noexcept {
    for (auto inner = chosen_.absorbed(f_, v); inner; inner = chosen_.absorbed(f_, v)) {
      v = word(inner.value(), 0);
    }
    const ir::value_info &info = f_.values()[v];
    if (info.kind == ir::value_kind::constant) {
      return place{place::kind::constant, reg::rax, 0, f_.constants()[info.definition]};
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

  void copy(reg to, const place &from) noexcept {
    if (from.where == place::kind::constant) {
      e_.move_immediate(to, from.bits);
    } else if (from.where == place::kind::stack) {
      e_.load(width::w64, to, memory{reg::rsp, from.offset});
    } else if (from.in != to) {
      e_.move(width::w64, to, from.in);
    }
  }
  /** @brief May change rax if neither is a register. */
  void copy(const place &to, const place &from) noexcept {
    if (to.where == place::kind::reg) {
      copy(to.in, from);
      return;
    }
    const memory at{reg::rsp, to.offset};
    if (from.where == place::kind::reg) {
      e_.store(width::w64, at, from.in);
    } else if (from.where == place::kind::constant && fits32(from.bits)) {
      e_.store_immediate(width::w64, at, low32(from.bits));
    } else {
      copy(reg::rax, from);
      e_.store(width::w64, at, reg::rax);
    }
  }

  /** @brief A register that holds the value: its home, or else @p other, into which it is loaded. */
  [[nodiscard]] reg in_some_register(const place &p, reg other) noexcept {
    if (p.where == place::kind::reg) {
      return p.in;
    }
    copy(other, p);
    return other;
  }

  /** @brief A register to compute @p to in: its home, unless @p busy, which is still to be read, is there. */
  [[nodiscard]] static reg work_register(const place &to, const place &busy) noexcept {
    return to.where == place::kind::reg && !busy.is(to.in) ? to.in : reg::rax;
  }

  /** @brief `op x, p`. A constant that is too long goes through @p other. */
  void alu(alu_op op, width w, reg x, const place &p, reg other) noexcept {
    if (p.where == place::kind::stack) {
      e_.alu(op, w, x, memory{reg::rsp, p.offset});
    } else if (p.where == place::kind::constant && (w != width::w64 || fits32(p.bits))) {
      e_.alu(op, w, x, low32(p.bits));
    } else {
      const reg r = in_some_register(p, other);
      e_.alu(op, w, x, r);
    }
  }

  /** @brief The address @p offset after the pointer @p v. What is not in a register is loaded into @p a and @p b. */
  [[nodiscard]] memory address(std::uint32_t v, std::int32_t offset, reg a, reg b) noexcept {
    memory at;
    at.offset = offset;
    const reloco::optional<ir::instruction> sum = chosen_.absorbed(f_, v);
    if (!sum) {
      at.base = in_some_register(home(v), a);
      return at;
    }
    at.base = in_some_register(home(word(sum.value(), 0)), a);
    add_index(at, word(sum.value(), 1), b);
    return at;
  }

  /** @brief The index @p v, which may be shifted. */
  void add_index(memory &at, std::uint32_t v, reg other) noexcept {
    const reloco::optional<ir::instruction> shifted = chosen_.absorbed(f_, v);
    if (shifted && shifted.value().op == opcode::integer) {
      at.shift = static_cast<std::uint8_t>(home(word(shifted.value(), 1)).bits);
      v = word(shifted.value(), 0);
    }
    at.index = in_some_register(home(v), other);
  }

  /** @brief The operand @p i of @p in is absorbed, and made by @p op. */
  [[nodiscard]] bool takes(const ir::instruction &in, std::size_t i, opcode op) const noexcept {
    const reloco::optional<ir::instruction> inner = chosen_.absorbed(f_, word(in, i));
    return inner && inner.value().op == op;
  }
  /** @brief Where the absorbed load that is the operand @p i of @p in loads from. May change rcx and rdx. */
  [[nodiscard]] memory loaded_from(const ir::instruction &in, std::size_t i) noexcept {
    const ir::instruction load = f_.instructions()[f_.values()[word(in, i)].definition];
    return address(word(load, 2), low32(word(load, 1)), reg::rcx, reg::rdx);
  }

  void clear_above(width w, reg x) noexcept {
    if (is_small(w)) {
      e_.zero_extend(w, x, x);
    }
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

  /** @brief All of `moves_`, as if every source was read before the first destination is written. May change rax. */
  void do_moves() noexcept {
    if (moves_.size() > most_direct) {
      for (std::size_t i = 0; i < moves_.size(); ++i) {
        if (moves_[i].from.where != place::kind::constant) {
          const place from = moves_[i].from;
          copy(passed(i), from);
          moves_[i].from = passed(i);
        }
      }
      for (std::size_t i = 0; i < moves_.size(); ++i) {
        const move one = moves_[i];
        copy(one.to, one.from);
      }
      moves_.clear();
      return;
    }
    while (!moves_.empty() && !failed_) {
      bool progress = false;
      for (std::size_t i = 0; i < moves_.size();) {
        const move one = moves_[i];
        if (!one.to.same(one.from) && is_needed(i, one.to)) {
          ++i;
          continue;
        }
        if (!one.to.same(one.from)) {
          copy(one.to, one.from);
        }
        moves_[i] = moves_[moves_.size() - 1U];
        const auto removed = moves_.try_pop_back();
        check(removed);
        progress = true;
      }
      if (!progress) {
        break_cycle();
      }
    }
  }

  /** @brief Every destination is still to be read. Registers are exchanged; for a word, a copy is read instead. */
  void break_cycle() noexcept {
    const move one = moves_[0];
    if (one.to.where == place::kind::reg && one.from.where == place::kind::reg) {
      e_.exchange(width::w64, one.to.in, one.from.in);
      for (move &each : moves_) {
        if (each.from.same(one.to)) {
          each.from = one.from;
        } else if (each.from.same(one.from)) {
          each.from = one.to;
        }
      }
      return;
    }
    const place spare = on_stack(words(spare_at_)); // there are slots, or there would be only registers
    copy(spare, one.to);
    for (move &each : moves_) {
      if (each.from.same(one.to)) {
        each.from = spare;
      }
    }
  }

  // --- Integers ---

  void integer(const ir::instruction &in) noexcept {
    if (in.of == type::i1) {
      truth(in);
      return;
    }
    switch (static_cast<ir::int_op>(in.sub)) {
    case ir::int_op::add:
      return two_operands(in, alu_op::add, true);
    case ir::int_op::sub:
      return two_operands(in, alu_op::sub, false);
    case ir::int_op::and_:
      return two_operands(in, alu_op::and_, true);
    case ir::int_op::or_:
      return two_operands(in, alu_op::or_, true);
    case ir::int_op::xor_:
      return two_operands(in, alu_op::xor_, true);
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
      return shift(in, shift_op::shl);
    case ir::int_op::lshr:
      return shift(in, shift_op::shr);
    case ir::int_op::ashr:
      return shift(in, shift_op::sar);
    case ir::int_op::rotl:
      return shift(in, shift_op::rol);
    case ir::int_op::rotr:
      return shift(in, shift_op::ror);
    case ir::int_op::umin:
      return choice(in, cond::above);
    case ir::int_op::umax:
      return choice(in, cond::below);
    case ir::int_op::smin:
      return choice(in, cond::greater);
    case ir::int_op::smax:
      return choice(in, cond::less);
    }
  }

  /** @brief Integers of one bit, where -1 and 1 are the same. Division by 0 gives 1, and leaves the dividend. */
  void truth(const ir::instruction &in) noexcept {
    copy(reg::rax, operand(in, 0));
    copy(reg::rcx, operand(in, 1));
    switch (static_cast<ir::int_op>(in.sub)) {
    case ir::int_op::add:
    case ir::int_op::sub:
    case ir::int_op::xor_:
      e_.alu(alu_op::xor_, width::w32, reg::rax, reg::rcx);
      break;
    case ir::int_op::mul:
    case ir::int_op::and_:
    case ir::int_op::umin:
    case ir::int_op::smax:
      e_.alu(alu_op::and_, width::w32, reg::rax, reg::rcx);
      break;
    case ir::int_op::or_:
    case ir::int_op::umax:
    case ir::int_op::smin:
      e_.alu(alu_op::or_, width::w32, reg::rax, reg::rcx);
      break;
    case ir::int_op::udiv:
    case ir::int_op::sdiv:
      e_.alu(alu_op::xor_, width::w32, reg::rcx, 1);
      e_.alu(alu_op::or_, width::w32, reg::rax, reg::rcx);
      break;
    case ir::int_op::urem:
    case ir::int_op::srem:
      e_.alu(alu_op::xor_, width::w32, reg::rcx, 1);
      e_.alu(alu_op::and_, width::w32, reg::rax, reg::rcx);
      break;
    case ir::int_op::umulh:
    case ir::int_op::smulh:
      e_.move_immediate(reg::rax, 0);
      break;
    default: // by 0, the only amount modulo 1
      break;
    }
    copy(result(in), in_register(reg::rax));
  }

  /** @brief A sum whose operand @p i is shifted. */
  void add_shifted(const ir::instruction &in, std::size_t i) noexcept {
    const place to = result(in);
    memory at;
    at.base = in_some_register(operand(in, 1U - i), reg::rax);
    add_index(at, word(in, i), reg::rcx);
    const reg x = to.where == place::kind::reg ? to.in : reg::rax;
    e_.load_address(width_of(in.of), x, at);
    copy(to, in_register(x));
  }

  /** @brief `a + b` in one instruction, if neither is in the register for the result. */
  [[nodiscard]] bool add_apart(const place &to, const place &a, const place &b, width w) noexcept {
    const bool short_enough = b.where == place::kind::constant && (w == width::w32 || fits32(b.bits));
    if (is_small(w) || to.where != place::kind::reg || a.where != place::kind::reg || to.same(a) || to.same(b) ||
        (b.where != place::kind::reg && !short_enough)) {
      return false;
    }
    memory at;
    at.base = a.in;
    if (short_enough) {
      at.offset = low32(b.bits);
    } else {
      at.index = b.in;
    }
    e_.load_address(w, to.in, at);
    return true;
  }

  void two_operands(const ir::instruction &in, alu_op op, bool commutes) noexcept {
    for (const std::size_t i : {std::size_t{1}, std::size_t{0}}) {
      if (takes(in, i, opcode::integer)) {
        add_shifted(in, i);
        return;
      }
    }
    place a = operand(in, 0);
    place b = operand(in, 1);
    const place to = result(in);
    if (commutes && (a.where == place::kind::constant || b.same(to))) {
      std::swap(a, b);
    }
    const width w = width_of(in.of);
    if (op == alu_op::add && add_apart(to, a, b, w)) {
      return;
    }
    const reg x = work_register(to, b);
    copy(x, a);
    alu(op, wide(w), x, b, reg::rcx);
    if (op == alu_op::add || op == alu_op::sub) {
      clear_above(w, x);
    }
    copy(to, in_register(x));
  }

  void product(const ir::instruction &in) noexcept {
    place a = operand(in, 0);
    place b = operand(in, 1);
    const place to = result(in);
    if (a.where == place::kind::constant || b.same(to)) {
      std::swap(a, b);
    }
    const width w = width_of(in.of);
    const reg x = work_register(to, b);
    if (b.where == place::kind::constant && fits32(b.bits)) {
      const reg from = in_some_register(a, x);
      e_.multiply(wide(w), x, from, low32(b.bits));
    } else {
      const reg by = in_some_register(b, reg::rcx);
      copy(x, a);
      e_.multiply(wide(w), x, by);
    }
    clear_above(w, x);
    copy(to, in_register(x));
  }

  void upper_product(const ir::instruction &in, bool is_signed) noexcept {
    const width w = width_of(in.of);
    copy(reg::rax, operand(in, 0));
    copy(reg::rcx, operand(in, 1));
    if (!is_small(w)) {
      e_.unary(is_signed ? unary_op::imul : unary_op::mul, w, reg::rcx);
      copy(result(in), in_register(reg::rdx));
      return;
    }
    if (is_signed) {
      e_.sign_extend(w, width::w32, reg::rax, reg::rax);
      e_.sign_extend(w, width::w32, reg::rcx, reg::rcx);
    }
    e_.multiply(width::w32, reg::rax, reg::rcx);
    e_.shift(shift_op::shr, width::w32, reg::rax, static_cast<std::uint8_t>(ir::integer_bits(in.of)));
    clear_above(w, reg::rax);
    copy(result(in), in_register(reg::rax));
  }

  /** @brief With the results that the IR defines where `div` and `idiv` would fault. */
  void division(const ir::instruction &in, bool is_signed, bool remainder) noexcept {
    const width w = width_of(in.of);
    const width size = wide(w);
    const place by = operand(in, 1);
    const bool known = by.where == place::kind::constant;
    const bool never_zero = known && by.bits != 0U;
    // In 32 bits, the least value of 8 or 16 divided by -1 is a number like any other.
    const bool never_minus_one = !is_signed || is_small(w) || (known && by.bits != ir::eval_sext(type::i1, in.of, 1));
    const label by_zero = e_.new_label();
    const label by_minus_one = e_.new_label();
    const label done = e_.new_label();
    copy(reg::rax, operand(in, 0));
    copy(reg::rcx, by);
    if (is_signed && is_small(w)) {
      e_.sign_extend(w, width::w32, reg::rax, reg::rax);
      e_.sign_extend(w, width::w32, reg::rcx, reg::rcx);
    }
    if (!never_zero) {
      e_.test(size, reg::rcx, reg::rcx);
      e_.jump_if(cond::equal, by_zero);
    }
    if (!never_minus_one) {
      e_.alu(alu_op::cmp, size, reg::rcx, -1);
      e_.jump_if(cond::equal, by_minus_one);
    }
    if (is_signed) {
      e_.sign_fill(size);
      e_.unary(unary_op::idiv, size, reg::rcx);
    } else {
      e_.move_immediate(reg::rdx, 0);
      e_.unary(unary_op::div, size, reg::rcx);
    }
    if (remainder) {
      e_.move(size, reg::rax, reg::rdx);
    }
    if (!never_minus_one) {
      e_.jump(done);
      e_.bind(by_minus_one);
      if (remainder) {
        e_.move_immediate(reg::rax, 0);
      } else {
        e_.unary(unary_op::neg, size, reg::rax);
      }
    }
    if (!never_zero) {
      e_.jump(done);
      e_.bind(by_zero);
      if (!remainder) {
        e_.move_immediate(reg::rax, ir::eval_sext(type::i1, in.of, 1));
      }
    }
    e_.bind(done);
    clear_above(w, reg::rax);
    copy(result(in), in_register(reg::rax));
  }

  void shift(const ir::instruction &in, shift_op op) noexcept {
    const width w = width_of(in.of);
    const unsigned bits = ir::integer_bits(in.of);
    const place amount = operand(in, 1);
    const place to = result(in);
    const bool known = amount.where == place::kind::constant;
    const reg x = to.where == place::kind::reg ? to.in : reg::rax;
    if (!known) {
      copy(reg::rcx, amount);
      if (is_small(w)) {
        e_.alu(alu_op::and_, width::w32, reg::rcx, static_cast<std::int32_t>(bits - 1U));
      }
    }
    copy(x, operand(in, 0));
    if (op == shift_op::sar && is_small(w)) {
      e_.sign_extend(w, width::w32, x, x);
    }
    const width size = op == shift_op::rol || op == shift_op::ror ? w : wide(w);
    if (known) {
      e_.shift(op, size, x, static_cast<std::uint8_t>(amount.bits & (bits - 1U)));
    } else {
      e_.shift_by_cl(op, size, x);
    }
    clear_above(w, x);
    copy(to, in_register(x));
  }

  /** @brief The first operand, or the second if @p other holds between the two. */
  void choice(const ir::instruction &in, cond other) noexcept {
    const width w = width_of(in.of);
    copy(reg::rax, operand(in, 0));
    const reg b = in_some_register(operand(in, 1), reg::rcx);
    e_.alu(alu_op::cmp, w, reg::rax, b);
    e_.move_if(other, wide(w), reg::rax, b);
    copy(result(in), in_register(reg::rax));
  }

  void unary(const ir::instruction &in) noexcept {
    const width w = width_of(in.of);
    const unsigned bits = ir::integer_bits(in.of);
    copy(reg::rax, operand(in, 0));
    const auto op = static_cast<ir::int_unary_op>(in.sub);
    if (in.of == type::i1) {
      if (op != ir::int_unary_op::neg && op != ir::int_unary_op::popcnt) {
        e_.alu(alu_op::xor_, width::w32, reg::rax, 1);
      }
      copy(result(in), in_register(reg::rax));
      return;
    }
    switch (op) {
    case ir::int_unary_op::neg:
      e_.unary(unary_op::neg, wide(w), reg::rax);
      break;
    case ir::int_unary_op::not_:
      e_.unary(unary_op::not_, wide(w), reg::rax);
      break;
    case ir::int_unary_op::clz:
      if (options_.lzcnt) {
        e_.bits(bit_op::lzcnt, wide(w), reg::rax, reg::rax);
      } else {
        // The number of the highest bit, turned around; for 0 what becomes the width.
        e_.move_immediate(reg::rcx, w == width::w64 ? 127U : 63U);
        e_.bits(bit_op::bsr, wide(w), reg::rax, reg::rax);
        e_.move_if(cond::equal, width::w32, reg::rax, reg::rcx);
        e_.alu(alu_op::xor_, width::w32, reg::rax, w == width::w64 ? 63 : 31);
      }
      if (is_small(w)) {
        e_.alu(alu_op::sub, width::w32, reg::rax, static_cast<std::int32_t>(32U - bits));
      }
      break;
    case ir::int_unary_op::ctz:
      if (is_small(w)) {
        e_.alu(alu_op::or_, width::w32, reg::rax, static_cast<std::int32_t>(1U << bits));
      }
      if (options_.bmi1) {
        e_.bits(bit_op::tzcnt, wide(w), reg::rax, reg::rax);
      } else {
        e_.move_immediate(reg::rcx, bits);
        e_.bits(bit_op::bsf, wide(w), reg::rax, reg::rax);
        e_.move_if(cond::equal, width::w32, reg::rax, reg::rcx);
      }
      break;
    case ir::int_unary_op::popcnt:
      if (options_.popcnt) {
        e_.bits(bit_op::popcnt, wide(w), reg::rax, reg::rax);
      } else {
        count_bits();
      }
      break;
    case ir::int_unary_op::bswap:
      if (w == width::w16) {
        e_.shift(shift_op::rol, w, reg::rax, 8);
      } else {
        e_.swap_bytes(w, reg::rax);
      }
      break;
    }
    clear_above(w, reg::rax);
    copy(result(in), in_register(reg::rax));
  }

  /** @brief Of rax, without `popcnt`: the sums of 2, 4 and 8 bits next to each other, and then of all bytes. */
  void count_bits() noexcept {
    const width w = width::w64;
    e_.move(w, reg::rcx, reg::rax);
    e_.shift(shift_op::shr, w, reg::rcx, 1);
    e_.move_immediate(reg::rdx, 0x5555555555555555U);
    e_.alu(alu_op::and_, w, reg::rcx, reg::rdx);
    e_.alu(alu_op::sub, w, reg::rax, reg::rcx);
    e_.move_immediate(reg::rdx, 0x3333333333333333U);
    e_.move(w, reg::rcx, reg::rax);
    e_.alu(alu_op::and_, w, reg::rax, reg::rdx);
    e_.shift(shift_op::shr, w, reg::rcx, 2);
    e_.alu(alu_op::and_, w, reg::rcx, reg::rdx);
    e_.alu(alu_op::add, w, reg::rax, reg::rcx);
    e_.move(w, reg::rcx, reg::rax);
    e_.shift(shift_op::shr, w, reg::rcx, 4);
    e_.alu(alu_op::add, w, reg::rax, reg::rcx);
    e_.move_immediate(reg::rdx, 0x0F0F0F0F0F0F0F0FU);
    e_.alu(alu_op::and_, w, reg::rax, reg::rdx);
    e_.move_immediate(reg::rdx, 0x0101010101010101U);
    e_.multiply(w, reg::rax, reg::rdx);
    e_.shift(shift_op::shr, w, reg::rax, 56);
  }

  // --- Results with a flag ---

  /** @brief The results are in rax and, as the condition @p c, in the flags. */
  void with_flag(const ir::instruction &in, cond c) noexcept {
    e_.set_if(c, reg::rcx);
    e_.zero_extend(width::w8, reg::rcx, reg::rcx);
    clear_above(width_of(in.of), reg::rax);
    copy(result(in, 0), in_register(reg::rax));
    copy(result(in, 1), in_register(reg::rcx));
  }

  void overflow(const ir::instruction &in) noexcept {
    const auto op = static_cast<ir::overflow_op>(in.sub);
    const width w = width_of(in.of);
    copy(reg::rax, operand(in, 0));
    if (in.of == type::i1) {
      copy(reg::rcx, operand(in, 1));
      e_.move(width::w32, reg::rdx, reg::rcx);
      if (op == ir::overflow_op::ssub) {
        e_.alu(alu_op::xor_, width::w32, reg::rdx, reg::rax); // -1 - 0 fits; 0 - -1 does not
        e_.alu(alu_op::and_, width::w32, reg::rcx, reg::rdx);
      } else {
        e_.alu(alu_op::and_, width::w32, reg::rcx, reg::rax);
        e_.alu(alu_op::xor_, width::w32, reg::rdx, reg::rax);
      }
      const bool multiplies = op == ir::overflow_op::smul || op == ir::overflow_op::umul;
      e_.move(width::w32, reg::rax, multiplies ? reg::rcx : reg::rdx);
      if (op == ir::overflow_op::umul) {
        e_.move_immediate(reg::rcx, 0);
      }
      copy(result(in, 0), in_register(reg::rax));
      copy(result(in, 1), in_register(reg::rcx));
      return;
    }
    if (op == ir::overflow_op::sadd || op == ir::overflow_op::ssub) {
      alu(op == ir::overflow_op::sadd ? alu_op::add : alu_op::sub, w, reg::rax, operand(in, 1), reg::rcx);
    } else {
      const reg by = in_some_register(operand(in, 1), reg::rcx);
      e_.unary(op == ir::overflow_op::smul ? unary_op::imul : unary_op::mul, w, by);
    }
    with_flag(in, cond::overflow);
  }

  void with_carry(const ir::instruction &in, bool subtracts) noexcept {
    const width w = width_of(in.of);
    copy(reg::rax, operand(in, 0));
    if (in.of == type::i1) {
      copy(reg::rcx, operand(in, 1));
      copy(reg::rdx, operand(in, 2));
      e_.alu(subtracts ? alu_op::sub : alu_op::add, width::w32, reg::rax, reg::rcx);
      e_.alu(subtracts ? alu_op::sub : alu_op::add, width::w32, reg::rax, reg::rdx);
      e_.move(width::w32, reg::rcx, reg::rax);
      e_.shift(shift_op::shr, width::w32, reg::rcx, subtracts ? 31 : 1);
      e_.alu(alu_op::and_, width::w32, reg::rax, 1);
      copy(result(in, 0), in_register(reg::rax));
      copy(result(in, 1), in_register(reg::rcx));
      return;
    }
    place b = operand(in, 1);
    if (b.where == place::kind::constant && !fits32(b.bits)) {
      copy(reg::rdx, b);
      b = in_register(reg::rdx);
    }
    copy(reg::rcx, operand(in, 2));
    e_.alu(alu_op::add, width::w8, reg::rcx, -1); // carries if it was 1
    alu(subtracts ? alu_op::sbb : alu_op::adc, w, reg::rax, b, reg::rdx);
    with_flag(in, cond::below);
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

  /** @brief Compares; what is returned holds if the `icmp` does. May change rax, rcx and rdx. */
  [[nodiscard]] cond compare(const ir::instruction &in) noexcept {
    if (takes(in, 0, opcode::load) || takes(in, 1, opcode::load)) {
      return compare_memory(in);
    }
    place a = operand(in, 0);
    place b = operand(in, 1);
    auto c = static_cast<ir::int_cond>(in.sub);
    if (in.of == type::i1 && c >= ir::int_cond::slt) {
      // As a signed number, 1 is -1: the order is the other way around.
      std::swap(a, b);
      c = static_cast<ir::int_cond>(static_cast<unsigned>(c) - static_cast<unsigned>(ir::int_cond::slt) +
                                    static_cast<unsigned>(ir::int_cond::ult));
    }
    const width w = width_of(in.of);
    const reg x = in_some_register(a, reg::rax);
    if (b.where == place::kind::constant && b.bits == 0U) {
      e_.test(w, x, x);
    } else {
      alu(alu_op::cmp, w, x, b, reg::rcx);
    }
    return condition_of(c);
  }

  [[nodiscard]] cond compare_memory(const ir::instruction &in) noexcept {
    const width w = width_of(in.of);
    const std::size_t i = takes(in, 0, opcode::load) ? 0U : 1U;
    const memory at = loaded_from(in, i);
    const place other = operand(in, 1U - i);
    if (i == 0U && other.where == place::kind::constant && (w != width::w64 || fits32(other.bits))) {
      e_.alu(alu_op::cmp, w, at, low32(other.bits));
    } else {
      const reg x = in_some_register(other, reg::rax);
      if (i == 0U) {
        e_.alu(alu_op::cmp, w, at, x);
      } else {
        e_.alu(alu_op::cmp, w, x, at);
      }
    }
    return condition_of(static_cast<ir::int_cond>(in.sub));
  }

  /** @brief Tests the `i1` @p v; what is returned holds if it is true. May change rax, rcx and rdx. */
  [[nodiscard]] cond condition(std::uint32_t v) noexcept {
    if (const reloco::optional<ir::instruction> by = chosen_.absorbed(f_, v); by && by.value().op == opcode::icmp) {
      return compare(by.value());
    }
    const place p = home(v);
    if (p.where == place::kind::stack) {
      e_.alu(alu_op::cmp, width::w32, memory{reg::rsp, p.offset}, 0);
    } else {
      const reg r = in_some_register(p, reg::rax);
      e_.test(width::w32, r, r);
    }
    return cond::not_equal;
  }

  void comparison(const ir::instruction &in) noexcept {
    const cond c = compare(in);
    e_.set_if(c, reg::rax);
    e_.zero_extend(width::w8, reg::rax, reg::rax);
    copy(result(in), in_register(reg::rax));
  }

  void select(const ir::instruction &in) noexcept {
    const cond c = condition(word(in, 0));
    // Moves leave the flags alone.
    copy(reg::rax, operand(in, 2));
    const reg chosen = in_some_register(operand(in, 1), reg::rcx);
    e_.move_if(c, width::w64, reg::rax, chosen);
    copy(result(in), in_register(reg::rax));
  }

  // --- Conversions and addresses ---

  void convert(const ir::instruction &in) noexcept {
    const type from = f_.values()[word(in, 0)].of;
    const place to = result(in);
    const reg x = to.where == place::kind::reg ? to.in : reg::rax;
    if (in.op == opcode::sext) {
      copy(x, operand(in, 0));
      extend_sign(from, x);
      if (in.of != type::i64) {
        e_.zero_extend(width_of(in.of), x, x);
      }
    } else if (in.op == opcode::trunc || (in.op == opcode::ptrtoint && in.of != type::i64)) {
      copy(x, operand(in, 0));
      if (in.of == type::i1) {
        e_.alu(alu_op::and_, width::w32, x, 1);
      } else {
        e_.zero_extend(width_of(in.of), x, x);
      }
    } else {
      copy(to, operand(in, 0));
      return;
    }
    copy(to, in_register(x));
  }

  /** @brief To 64 bits, in place. */
  void extend_sign(type from, reg x) noexcept {
    if (from == type::i1) {
      e_.unary(unary_op::neg, width::w64, x);
    } else if (from != type::i64) {
      e_.sign_extend(width_of(from), width::w64, x, x);
    }
  }

  /** @brief The address of memory in the frame. */
  void stack_slot(const ir::instruction &in) noexcept {
    const place to = result(in);
    const reg x = to.where == place::kind::reg ? to.in : reg::rax;
    e_.load_address(width::w64, x, memory{reg::rsp, static_cast<std::int32_t>(areas_.take())});
    copy(to, in_register(x));
  }

  void pointer(const ir::instruction &in) noexcept {
    const place to = result(in);
    if (takes(in, 1, opcode::integer)) {
      memory at;
      at.base = in_some_register(operand(in, 0), reg::rax);
      add_index(at, word(in, 1), reg::rcx);
      const reg sum = to.where == place::kind::reg ? to.in : reg::rax;
      e_.load_address(width::w64, sum, at);
      copy(to, in_register(sum));
      return;
    }
    place by = operand(in, 1);
    if (in.op == opcode::ptradd_s && by.where == place::kind::constant) {
      by.bits = ir::eval_sext(in.of, type::i64, by.bits);
    } else if (in.op == opcode::ptradd_s) {
      copy(reg::rcx, by);
      extend_sign(in.of, reg::rcx);
      by = in_register(reg::rcx);
    }
    if (add_apart(to, operand(in, 0), by, width::w64)) {
      return;
    }
    const reg x = work_register(to, by);
    copy(x, operand(in, 0));
    alu(alu_op::add, width::w64, x, by, reg::rcx);
    copy(to, in_register(x));
  }

  // --- Memory ---

  void access(const ir::instruction &in) noexcept {
    const bool stores = in.op == opcode::store;
    const std::size_t pointer_at = stores ? 3U : 2U;
    const bool has_slow = in.flags.contains(ir::attribute::has_slow);
    label back{};
    if (has_slow) {
      const cond fast = condition(word(in, pointer_at + 1U));
      back = detour_unless(fast, static_cast<std::uint32_t>(pointer_at + 2U));
    }
    const width w = width_of(in.of);
    const bool swaps = in.flags.contains(ir::attribute::big) && w != width::w8;
    const memory where = address(word(in, pointer_at), low32(word(in, 1)), reg::rax, reg::rcx);
    if (stores) {
      store(w, where, operand(in, 2), swaps);
    } else {
      const place to = result(in);
      const reg x = to.where == place::kind::reg ? to.in : reg::rax;
      e_.load(w, x, where);
      if (swaps) {
        swap_bytes(w, x);
      }
      copy(to, in_register(x));
    }
    if (has_slow) {
      e_.bind(back);
    }
  }

  void store(width w, memory where, const place &what, bool swaps) noexcept {
    if (what.where == place::kind::constant && !swaps && (w != width::w64 || fits32(what.bits))) {
      e_.store_immediate(w, where, low32(what.bits));
      return;
    }
    if (!swaps) {
      const reg from = in_some_register(what, reg::rdx);
      e_.store(w, where, from);
      return;
    }
    copy(reg::rdx, what);
    swap_bytes(w, reg::rdx);
    e_.store(w, where, reg::rdx);
  }

  // --- Atomics. Every load acquires, and every store releases ---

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

  void fence(ir::memory_order order) noexcept {
    if (order == ir::memory_order::seq_cst) {
      e_.fence();
    }
  }

  /** @brief Where @p in accesses the memory. May change rcx. */
  [[nodiscard]] memory atomic_place(const ir::instruction &in) noexcept {
    return address(word(in, ir::pointer_operand(in.op)), low32(word(in, 1)), reg::rcx, reg::rdx);
  }
  void atomic_load(const ir::instruction &in) noexcept {
    const place to = result(in);
    const reg x = to.where == place::kind::reg ? to.in : reg::rax;
    const memory from = atomic_place(in);
    e_.load(width_of(in.of), x, from);
    copy(to, in_register(x));
  }
  void atomic_store(const ir::instruction &in) noexcept {
    const width w = width_of(in.of);
    const memory to = atomic_place(in);
    if (ir::order_of(in) != ir::memory_order::seq_cst) {
      store(w, to, operand(in, 2), false);
      return;
    }
    copy(reg::rdx, operand(in, 2));
    e_.exchange(w, to, reg::rdx);
  }

  void atomic_change(const ir::instruction &in) noexcept {
    const width w = width_of(in.of);
    const ir::atomic_op op = ir::atomic_op_of(in);
    const memory at = atomic_place(in);
    const place by = operand(in, 2);
    if (chosen_.uses(in.first_result) == 0U && op <= ir::atomic_op::xor_) {
      change_only(alu_of(op), w, at, by);
      return;
    }
    if (op == ir::atomic_op::add || op == ir::atomic_op::xchg) {
      copy(reg::rdx, by);
      if (op == ir::atomic_op::add) {
        e_.lock();
        e_.exchange_add(w, at, reg::rdx);
      } else {
        e_.exchange(w, at, reg::rdx);
      }
      copy(result(in), in_register(reg::rdx));
      return;
    }
    const label again = e_.new_label();
    e_.load(w, reg::rax, at);
    e_.bind(again);
    copy(reg::rdx, by);
    if (op <= ir::atomic_op::xor_) {
      e_.alu(alu_of(op), wide(w), reg::rdx, reg::rax);
    } else {
      e_.alu(alu_op::cmp, w, reg::rdx, reg::rax);
      e_.move_if(replaces(op), wide(w), reg::rdx, reg::rax);
    }
    e_.lock();
    e_.compare_exchange(w, at, reg::rdx);
    e_.jump_if(cond::not_equal, again);
    copy(result(in), in_register(reg::rax));
  }
  /** @brief The same if nobody wants to know what was there. */
  void change_only(alu_op op, width w, memory at, const place &by) noexcept {
    if (by.where == place::kind::constant && (w != width::w64 || fits32(by.bits))) {
      e_.lock();
      e_.alu(op, w, at, low32(by.bits));
      return;
    }
    const reg r = in_some_register(by, reg::rdx);
    e_.lock();
    e_.alu(op, w, at, r);
  }
  [[nodiscard]] static constexpr alu_op alu_of(ir::atomic_op op) noexcept {
    return op == ir::atomic_op::add    ? alu_op::add
           : op == ir::atomic_op::and_ ? alu_op::and_
           : op == ir::atomic_op::or_  ? alu_op::or_
                                       : alu_op::xor_;
  }
  /** @brief When the memory stays as it is, after a comparison of the operand with it. */
  [[nodiscard]] static constexpr cond replaces(ir::atomic_op op) noexcept {
    return op == ir::atomic_op::umin   ? cond::above
           : op == ir::atomic_op::umax ? cond::below
           : op == ir::atomic_op::smin ? cond::greater
                                       : cond::less;
  }

  void atomic_exchange(const ir::instruction &in) noexcept {
    const width w = width_of(in.of);
    const memory at = atomic_place(in);
    const reg wanted = in_some_register(operand(in, 3), reg::rdx);
    copy(reg::rax, operand(in, 2));
    e_.lock();
    e_.compare_exchange(w, at, wanted);
    with_flag(in, cond::equal);
  }

  void swap_bytes(width w, reg x) noexcept {
    if (w == width::w16) {
      e_.shift(shift_op::rol, w, x, 8);
    } else {
      e_.swap_bytes(w, x);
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
    e_.jump_if(arch::x86_64::negate(c), s.from);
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
      copy(home(info.first_parameter + i), passed(i));
    }
  }

  void resume(const ir::instruction &in) noexcept {
    for (std::uint32_t i = 0; i < in.operand_count; ++i) {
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
        e_.alu(alu_op::cmp, width::w32, site_number(), static_cast<std::int32_t>(s));
        e_.jump_if(cond::not_equal, another);
      }
      const ir::instruction &from = f_.instructions()[to.instruction];
      for (std::uint32_t i = 0; i < from.result_count; ++i) {
        copy(result(from, i), passed(i));
      }
      e_.jump(to.back);
      e_.bind(another);
    }
  }

  [[nodiscard]] memory site_number() const noexcept { return memory{reg::rsp, saved(16).offset}; }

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
    const label to = label_of(in, at);
    e_.jump_if(c, to);
  }
  /** @brief Where to jump for the target at the operand @p at: the block, or a stub if that needs moves. */
  [[nodiscard]] label label_of(const ir::instruction &in, std::uint32_t at) noexcept {
    if (!needs_moves(in, at)) {
      return blocks_[word(in, at)];
    }
    stub s;
    s.from = e_.new_label();
    s.instruction = at_;
    s.target = at;
    const auto added = stubs_.try_push_back(s);
    check(added);
    return s.from;
  }

  // --- Many ways: see `switching.hpp` ---

  void many_ways(const ir::instruction &in) noexcept {
    const ir::function &f = f_;
    const reloco::allocator_ref alloc = blocks_.get_allocator();
    const auto written = try_write_switch<label>(*this, f, in, alloc);
    check(written);
  }
  [[nodiscard]] reg switched(const ir::instruction &in) noexcept { return in_some_register(operand(in, 0), reg::rax); }
  void jump_if_equal(reg r, type t, std::uint64_t n, label l) noexcept {
    compare_with(r, t, n);
    e_.jump_if(cond::equal, l);
  }
  void jump_if_below(reg r, type t, std::uint64_t n, label l) noexcept {
    compare_with(r, t, n);
    e_.jump_if(cond::below, l);
  }
  /** @brief Small values are held in 32 bits, extended with zeros. */
  void compare_with(reg r, type t, std::uint64_t n) noexcept {
    const width w = wide(width_of(t));
    place by;
    by.bits = n;
    if (n == 0U) {
      e_.test(w, r, r);
    } else {
      alu(alu_op::cmp, w, r, by, reg::rcx);
    }
  }
  void jump_into(reg r, type t, const jump_table &table, label otherwise) noexcept {
    const width w = wide(width_of(t));
    reg index = r;
    if (table.first != 0U) {
      place by;
      by.bits = table.first;
      e_.move(w, reg::rdx, r); // r may be rax, and is still needed
      alu(alu_op::sub, w, reg::rdx, by, reg::rcx);
      index = reg::rdx;
    }
    if (!table.complete) {
      compare_with(index, t, std::uint64_t{table.entries} - 1U);
      e_.jump_if(cond::above, otherwise);
    }
    constexpr std::size_t lea = 7;
    constexpr std::size_t rest = 4 + 2; // of the next two instructions
    const std::size_t after = e_.size() + lea;
    const std::size_t entries = (after + rest + table_entry_size - 1U) / table_entry_size * table_entry_size;
    e_.load_address_after(reg::rcx, static_cast<std::int32_t>(entries - after));
    e_.load_address(width::w64, reg::rcx, memory{reg::rcx, 0, index, 3});
    e_.jump(reg::rcx);
    e_.align(table_entry_size);
  }
  static constexpr std::size_t table_entry_size = 8;
  void table_entry(label l) noexcept {
    e_.jump(l); // 2 or 5 bytes
    e_.align(table_entry_size);
  }
  void between_instructions() noexcept {}
  void after_jump() noexcept {}

  void branch(const ir::instruction &in) noexcept {
    const cond c = condition(word(in, 0));
    const std::uint32_t otherwise = word(in, 2) + 3U;
    // The way that needs no moves, or is not next, is the jump.
    const bool invert = word(in, 1) == next_block_ || (needs_moves(in, 1) && !needs_moves(in, otherwise));
    go_to_if(invert ? arch::x86_64::negate(c) : c, in, invert ? otherwise : 1U);
    go_to(in, invert ? 1U : otherwise);
  }

  void emit_stubs() noexcept {
    if (!stubs_.empty()) {
      position(source_position::unknown);
    }
    for (std::size_t each = 0; each < stubs_.size(); ++each) {
      const stub s = stubs_[each];
      const ir::instruction in = f_.instructions()[s.instruction];
      e_.bind(s.from);
      if (s.what == stub::kind::leave) {
        pass_arguments(in, s.target);
        do_moves();
      } else {
        const std::uint32_t count = word(in, std::size_t{s.target} + 1U);
        for (std::uint32_t i = 0; i < count; ++i) {
          copy(passed(i), operand(in, std::size_t{s.target} + 2U + i));
        }
        e_.store_immediate(width::w32, site_number(), static_cast<std::int32_t>(s.site));
      }
      e_.jump(blocks_[word(in, s.target)]);
    }
    stubs_.clear();
  }

  // --- Calls ---

  /** @brief The address of @p callee, an external or a link, to rax. */
  void load_target(ir::symbol callee) noexcept {
    e_.move_address(reg::rax, 0);
    const auto added = out_.addresses.try_push_back(address_slot{static_cast<std::uint32_t>(e_.size() - 8U), callee});
    check(added);
    if (m_.symbols()[callee.index].kind == ir::symbol_kind::link) {
      e_.load(width::w64, reg::rax, memory{reg::rax, 0});
    }
  }

  void call(const ir::instruction &in) noexcept {
    const ir::symbol callee{word(in, 0)};
    const ir::symbol_info &info = m_.symbols()[callee.index];
    const bool external = info.kind == ir::symbol_kind::external;
    if (info.shape.result_count > (external ? 2U : result_registers.size())) {
      refuse("the call has more results than there are registers for them");
      return;
    }
    for (std::uint32_t i = 0; i < ir::argument_count(in); ++i) {
      add_move(i < argument_registers.size() ? in_register(argument_registers[i])
                                             : on_stack(words(i - argument_registers.size())),
               operand(in, i + std::size_t{1}));
    }
    const bool indirect = ir::is_indirect(in.op);
    if (indirect) {
      add_move(in_register(call_register), operand(in, in.operand_count - std::size_t{1}));
    }
    do_moves();
    if (indirect) {
      e_.call(call_register);
    } else if (external || info.kind == ir::symbol_kind::link) {
      load_target(callee);
      e_.call(reg::rax);
    } else {
      e_.call(functions_[callee.index]);
    }
    for (std::uint32_t i = 0; i < in.result_count; ++i) {
      const type t = f_.values()[std::size_t{in.first_result} + i].of;
      if (external && t == type::i1) {
        e_.alu(alu_op::and_, width::w32, result_registers[i], 1);
      } else if (external && width_of(t) != width::w64) {
        e_.zero_extend(width_of(t), result_registers[i], result_registers[i]);
      }
      add_move(result(in, i), in_register(result_registers[i]));
    }
    do_moves();
  }

  void tail_call(const ir::instruction &in) noexcept {
    const std::uint32_t count = ir::argument_count(in);
    if (arguments_on_stack(count) > arguments_on_stack(f_.blocks()[0].shape.parameter_count)) {
      refuse("the tail call passes more arguments on the stack than its function was given");
      return;
    }
    for (std::uint32_t i = 0; i < count; ++i) {
      add_move(i < argument_registers.size() ? in_register(argument_registers[i])
                                             : incoming(i - argument_registers.size()),
               operand(in, i + std::size_t{1}));
    }
    const bool indirect = ir::is_indirect(in.op);
    if (indirect) {
      add_move(in_register(call_register), operand(in, in.operand_count - std::size_t{1}));
    }
    do_moves();
    epilogue();
    if (indirect) {
      e_.jump(call_register);
    } else if (m_.symbols()[word(in, 0)].kind == ir::symbol_kind::link) {
      load_target(ir::symbol{word(in, 0)});
      e_.jump(reg::rax);
    } else {
      e_.jump(functions_[word(in, 0)]);
    }
  }

  void ret(const ir::instruction &in) noexcept {
    const bool host = m_.symbols()[f_.self().index].kind == ir::symbol_kind::host;
    if (in.operand_count > (host ? 2U : result_registers.size())) {
      refuse("the function has more results than there are registers for them");
      return;
    }
    for (std::uint32_t i = 0; i < in.operand_count; ++i) {
      add_move(in_register(result_registers[i]), operand(in, i));
    }
    do_moves();
    epilogue();
    e_.ret();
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
      return access(in);
    case opcode::detour:
      return detour(in);
    case opcode::call:
    case opcode::call_indirect:
      return call(in);
    case opcode::guard: {
      const cond c = condition(word(in, 0));
      return go_to_if(arch::x86_64::negate(c), in, 1);
    }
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

  void position(std::uint32_t number) noexcept {
    const auto added = out_.positions.try_push_back(source_position{static_cast<std::uint32_t>(e_.size()), number});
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
          instruction(in);
        }
      }
    }
    emit_stubs();
  }

  encoder &e_;
  const ir::module &m_;
  const ir::function &f_;
  reloco::span<const label> functions_;
  x86_64_options options_;
  machine_code &out_;
  selection chosen_;
  allocation homes_;
  reloco::vector<label> blocks_;
  reloco::vector<move> moves_;
  reloco::vector<stub> stubs_;
  reloco::vector<site> sites_;
  reloco::vector<std::uint32_t> first_site_; ///< By block.
  stack_areas areas_;
  std::size_t passed_at_ = 0; ///< In words, as the next three.
  std::size_t saved_at_ = 0;
  std::size_t spare_at_ = 0;
  std::size_t slots_at_ = 0;
  std::size_t pushed_ = 0;
  std::int32_t frame_ = 0;     ///< Bytes below the saved registers.
  std::uint32_t block_ = none; ///< Being generated.
  std::uint32_t at_ = none;    ///< The instruction being generated.
  std::uint32_t next_block_ = none;
  bool failed_ = false;
  ir::problem problem_{};
};

/** @brief Generates all functions, one after another. */
class RELOCO_OWNER module_generator {
public:
  module_generator(const ir::module &m RELOCO_LIFETIMEBOUND, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND,
                   const x86_64_options &options) noexcept
      : m_(m), alloc_(alloc), options_(options), e_(alloc), functions_(alloc) {}

  [[nodiscard]] reloco::expected<machine_code, ir::problem> try_generate() noexcept {
    machine_code out(alloc_, arch::arch_id::x86_64);
    for (std::size_t i = 0; i < m_.symbols().size(); ++i) {
      const label l = e_.new_label();
      if (!functions_.try_push_back(l)) {
        return no_memory();
      }
    }
    for (std::uint32_t i = 0; i < m_.symbols().size(); ++i) {
      if (!ir::has_body(m_.symbols()[i].kind)) {
        continue;
      }
      const ir::function &f = m_.functions()[m_.symbols()[i].body];
      if (const auto fine = ir::verify(m_, f, alloc_); !fine) {
        return reloco::unexpected(fine.error());
      }
      e_.align(16);
      e_.bind(functions_[i]);
      function_generator one(e_, m_, f, functions_, options_, out, alloc_);
      if (const auto done = one.try_generate(); !done) {
        return reloco::unexpected(done.error());
      }
    }
    if (!e_.try_finish()) {
      return no_memory();
    }
    for (std::size_t i = 0; i < functions_.size(); ++i) {
      const bool there = ir::has_body(m_.symbols()[i].kind);
      if (!out.entries.try_push_back(there ? e_.position(functions_[i]) : machine_code::nowhere)) {
        return no_memory();
      }
    }
    if (!try_list_links(m_, out)) {
      return no_memory();
    }
    out.bytes = e_.take();
    return out;
  }

private:
  [[nodiscard]] static reloco::unexpected<ir::problem> no_memory() noexcept {
    return reloco::unexpected(ir::problem{reloco::error::allocation_failed, "out of memory", none, none});
  }

  const ir::module &m_;
  reloco::allocator_ref alloc_;
  x86_64_options options_;
  encoder e_;
  reloco::vector<label> functions_; ///< By symbol.
};

} // namespace detail::x86

MICROJIT_API reloco::expected<machine_code, ir::problem>
try_compile_x86_64(const ir::module &m, reloco::allocator_ref alloc, const x86_64_options &options) noexcept {
  detail::x86::module_generator all(m, alloc, options);
  return all.try_generate();
}
