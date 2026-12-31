// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file generator.hpp
 * @brief What the code generators for load/store architectures have in common: where values are, moves that happen at
 * once, branches, slow blocks, and the order of everything. Not for use on its own.
 *
 * `generator_base<Derived, Machine>` generates one function. @p Machine has the types `encoder`, `reg`, `label`, `word`
 * (an unsigned integer of the size of a register) and `truth` (something to test in a conditional jump), with
 * `negate(truth)`, `held(type, bits)`, which gives what a register holds for a constant, and the registers `homes` for
 * values and `work_2`, which only cycles of moves use.
 *
 * @p Derived has, as far as they are named here: `rules()`, `copy(place, place)`, `copy(reg, place)`,
 * `condition(value)`, `jump_if(truth, label)`, `instruction(in)`, `lay_out_frame()`, `prologue()`, `finish()`,
 * `note_site(n)`, `jump_unless_site(n, label)`, `between_instructions()`, which may put data into the code if it jumps
 * over it and changes nothing, and `after_jump()`, which may put it there.
 */

#include <microjit/codegen/allocation.hpp>
#include <microjit/codegen/machine_code.hpp>
#include <microjit/codegen/selection.hpp>
#include <microjit/codegen/stack_areas.hpp>
#include <microjit/codegen/switching.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/verifier.hpp>

#include <reloco/allocator.hpp>
#include <reloco/bit_ops.hpp>
#include <reloco/error.hpp>
#include <reloco/expected.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/optional.hpp>
#include <reloco/vector.hpp>

#include <cstddef>
#include <cstdint>

namespace microjit::codegen::detail {

/** @brief Where the bits of a value are: a register, a word at sp + `offset`, or a constant. */
template <class Reg, class Word> struct value_place {
  enum class kind : std::uint8_t { reg, stack, constant };
  kind where = kind::constant;
  Reg in{};
  std::int32_t offset = 0;
  Word bits = 0;

  [[nodiscard]] bool is(Reg r) const noexcept { return where == kind::reg && in == r; }
  [[nodiscard]] bool is_constant() const noexcept { return where == kind::constant; }
  [[nodiscard]] bool same(const value_place &o) const noexcept {
    return where == o.where && where != kind::constant && (where == kind::reg ? in == o.in : offset == o.offset);
  }
};

[[nodiscard]] constexpr unsigned count_ones(std::uint32_t bits) noexcept {
  unsigned count = 0;
  for (; bits != 0U; bits &= bits - 1U) {
    ++count;
  }
  return count;
}

template <class Derived, class Machine> class RELOCO_OWNER generator_base {
public:
  using encoder = typename Machine::encoder;
  using reg = typename Machine::reg;
  using label = typename Machine::label;
  using truth = typename Machine::truth;
  using word_type = typename Machine::word;
  using place = value_place<reg, word_type>;

  /** @brief Once. */
  [[nodiscard]] reloco::expected<void, ir::problem> try_generate() noexcept {
    const selection_rules wanted = self().rules();
    const auto selected = chosen_.try_compute(f_, wanted);
    check(selected);
    if (!failed_) {
      const register_file where = self().registers();
      const auto computed = homes_.try_compute(f_, chosen_, where);
      check(computed);
    }
    if (!failed_) {
      self().lay_out_frame();
    }
    if (!failed_) {
      position(source_position::unknown);
      self().prologue();
      all_blocks();
      self().finish();
    }
    if (failed_) {
      return reloco::unexpected(problem_);
    }
    return {};
  }

protected:
  static constexpr std::uint32_t none = ir::handle<void>::none;
  static constexpr std::size_t most_direct = 32; ///< More moves are done in two steps, as that takes linear time.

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

  generator_base(encoder &e RELOCO_LIFETIMEBOUND, const ir::module &m RELOCO_LIFETIMEBOUND,
                 const ir::function &f RELOCO_LIFETIMEBOUND, machine_code &out RELOCO_LIFETIMEBOUND,
                 reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : e_(e), m_(m), f_(f), out_(out), chosen_(alloc), homes_(alloc), blocks_(alloc), moves_(alloc), stubs_(alloc),
        sites_(alloc), first_site_(alloc), areas_(alloc) {}
  generator_base(const generator_base &) = delete;
  generator_base &operator=(const generator_base &) = delete;
  ~generator_base() = default;

  /** @brief Where values may be. A target may have reasons to leave some out. */
  [[nodiscard]] static constexpr register_file registers() noexcept { return Machine::homes; }
  /** @brief All but the registers @p taken, if @p takes is true for some instruction. */
  template <class Takes>
  [[nodiscard]] register_file registers_without(std::uint32_t taken, Takes &&takes) const noexcept {
    register_file left = Machine::homes;
    for (const ir::instruction &in : f_.instructions()) {
      if (takes(in)) {
        left.lost &= ~taken;
        left.kept &= ~taken;
        break;
      }
    }
    return left;
  }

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

  // --- The stack: from sp up, what calls need, passed values, saved registers and the number of a site, some words
  // that the target needs, slots, and the `stack_slot`s ---

  [[nodiscard]] static constexpr place in_register(reg r) noexcept { return place{place::kind::reg, r, 0, 0}; }
  [[nodiscard]] static constexpr place on_stack(std::int32_t offset) noexcept {
    return place{place::kind::stack, reg{}, offset, 0};
  }
  [[nodiscard]] static constexpr place number(word_type n) noexcept {
    return place{place::kind::constant, reg{}, 0, n};
  }
  [[nodiscard]] std::int32_t bytes(std::size_t words) const noexcept {
    return static_cast<std::int32_t>(words * word_bytes_);
  }
  /** @brief Values on their way to and from slow blocks. */
  [[nodiscard]] place passed(std::size_t i) const noexcept { return on_stack(bytes(passed_at_ + i)); }
  /** @brief For the register @p r while a slow block runs. Only those that are a home have a place. */
  [[nodiscard]] place saved(unsigned r) const noexcept {
    return on_stack(bytes(saved_at_ + count_ones(homes_.used() & ((std::uint32_t{1} << r) - 1U))));
  }
  [[nodiscard]] std::int32_t site_number() const noexcept { return bytes(saved_at_ + count_ones(homes_.used())); }
  [[nodiscard]] place own_word(std::size_t i) const noexcept { return on_stack(bytes(own_at_ + i)); }
  [[nodiscard]] place slot(std::size_t i) const noexcept { return on_stack(bytes(slots_at_ + i)); }

  /** @brief The greatest alignment that a stack slot needs, or 0 if there is none. */
  [[nodiscard]] std::size_t area_alignment() const noexcept { return areas_.alignment(); }
  /** @brief How far from sp the next stack slot is. */
  [[nodiscard]] std::uint32_t take_area() noexcept { return areas_.take(); }
  /** @brief Adds the stack slots to a frame of @p words, and returns the words in all. */
  [[nodiscard]] std::size_t with_areas(std::size_t words) noexcept {
    const auto all = areas_.try_arrange(f_, words, word_bytes_);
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

  /**
   * @brief Decides where these are, and returns the number of all words.
   *
   * @p outgoing is what calls need, @p own the words for the target.
   */
  [[nodiscard]] std::size_t arrange_stack(std::size_t outgoing, std::size_t own) noexcept {
    std::size_t passing = 0;
    bool has_slow = false;
    auto need = [&passing](std::size_t count) { passing = passing < count ? count : passing; };
    for (const ir::block_info &b : f_.blocks()) {
      const bool slow = b.kind == ir::block_kind::slow;
      has_slow = has_slow || slow;
      need(slow || b.shape.parameter_count > most_direct ? b.shape.parameter_count : 0U);
      need(b.shape.result_count);
    }
    for (const ir::instruction &in : f_.instructions()) {
      const bool calls = ir::is_call(in.op) || ir::is_tail_call(in.op);
      need(calls && in.operand_count > most_direct ? in.operand_count : 0U);
    }
    passed_at_ = outgoing;
    saved_at_ = passed_at_ + passing;
    own_at_ = saved_at_ + (has_slow ? count_ones(homes_.used()) + std::size_t{1} : 0U);
    slots_at_ = own_at_ + own;
    return with_areas(slots_at_ + homes_.slots());
  }

  // --- Values ---

  /** @brief Where @p v is. If it is absorbed, it must be a `zext`, which is where its operand is. */
  [[nodiscard]] place home(std::uint32_t v) const noexcept {
    for (auto inner = chosen_.absorbed(f_, v); inner; inner = chosen_.absorbed(f_, v)) {
      v = word(inner.value(), 0);
    }
    const ir::value_info info = f_.values()[v];
    if (info.kind == ir::value_kind::constant) {
      return number(static_cast<word_type>(Machine::held(info.of, f_.constants()[info.definition])));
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
  /** @brief The operand @p i of @p in is absorbed, and made by @p op. */
  [[nodiscard]] bool takes(const ir::instruction &in, std::size_t i, ir::opcode op) const noexcept {
    const reloco::optional<ir::instruction> inner = chosen_.absorbed(f_, word(in, i));
    return inner && inner.value().op == op;
  }

  // --- Moves that happen at once ---

  void add_move(const place &to, const place &from) noexcept {
    if (!to.same(from)) {
      const auto added = moves_.try_push_back(move{to, from});
      check(added);
    }
  }
  /** @brief All of `moves_`, as if every source was read before the first destination is written. */
  void do_moves() noexcept {
    if (moves_.size() > most_direct) {
      move_in_two_steps();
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
        self().copy(one.to, one.from);
        moves_[i] = moves_[moves_.size() - 1U];
        const auto removed = moves_.try_pop_back();
        check(removed);
        progress = true;
      }
      if (!progress) {
        // Every destination is still to be read. One is read from a copy instead; its whole circle ends before the
        // next.
        const place first = moves_[0].to;
        self().copy(Machine::work_2, first);
        for (move &each : moves_) {
          if (each.from.same(first)) {
            each.from = in_register(Machine::work_2);
          }
        }
      }
    }
  }

  // --- Slow blocks ---

  /** @brief Goes to a slow block if @p c does not hold; the label is where that comes back to. */
  [[nodiscard]] label detour_unless(truth c, std::uint32_t target) noexcept {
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
    self().jump_if(Machine::negate(c), s.from);
    return back.back;
  }
  void detour(const ir::instruction &in) noexcept {
    const truth c = self().condition(word(in, 0));
    const label back = detour_unless(c, 2);
    self().copy(result(in), operand(in, 1));
    e_.bind(back);
  }
  void resume(const ir::instruction &in) noexcept {
    for (std::uint32_t i = 0; i < in.operand_count; ++i) {
      self().between_instructions();
      self().copy(passed(i), operand(in, i));
    }
    for (std::uint32_t left = homes_.changed_by(in.parent); left != 0U; left &= left - 1U) {
      const unsigned r = reloco::trailing_zeros(left);
      self().copy(static_cast<reg>(r), saved(r));
    }
    if (first_site_[in.parent] == none) {
      e_.trap(); // nothing leads here
    }
    for (std::uint32_t s = first_site_[in.parent]; s != none; s = sites_[s].next) {
      const site to = sites_[s];
      const label another = e_.new_label();
      if (to.next != none) {
        self().jump_unless_site(s, another);
      }
      const ir::instruction from = f_.instructions()[to.instruction];
      for (std::uint32_t i = 0; i < from.result_count; ++i) {
        self().copy(result(from, i), passed(i));
      }
      e_.jump(to.back);
      self().after_jump();
      e_.bind(another);
    }
  }

  // --- Control ---

  void go_to(const ir::instruction &in, std::uint32_t at) noexcept {
    pass_arguments(in, at);
    do_moves();
    if (word(in, at) != next_block_) {
      e_.jump(blocks_[word(in, at)]);
    }
  }
  /** @brief Jumps to a target if @p c holds, through a stub if that needs moves. */
  void go_to_if(truth c, const ir::instruction &in, std::uint32_t at) noexcept {
    const label to = label_of(in, at);
    self().jump_if(c, to);
  }
  void branch(const ir::instruction &in) noexcept {
    const truth c = self().condition(word(in, 0));
    const std::uint32_t otherwise = word(in, 2) + 3U;
    // The way that needs no moves, or is not next, is the jump.
    const bool invert = word(in, 1) == next_block_ || (needs_moves(in, 1) && !needs_moves(in, otherwise));
    go_to_if(invert ? Machine::negate(c) : c, in, invert ? otherwise : 1U);
    go_to(in, invert ? 1U : otherwise);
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
  void many_ways(const ir::instruction &in) noexcept {
    const ir::function &f = f_;
    const reloco::allocator_ref alloc = blocks_.get_allocator();
    const auto written = try_write_switch<label>(self(), f, in, alloc);
    check(written);
  }
  void guard(const ir::instruction &in) noexcept {
    const truth c = self().condition(word(in, 0));
    go_to_if(Machine::negate(c), in, 1);
  }

  void position(std::uint32_t source) noexcept {
    const auto added = out_.positions.try_push_back(source_position{static_cast<std::uint32_t>(e_.size()), source});
    check(added);
  }

private:
  [[nodiscard]] Derived &self() noexcept RELOCO_LIFETIMEBOUND {
    RELOCO_UNSAFE("only Derived has this as a base") { return static_cast<Derived &>(*this); }
  }

  [[nodiscard]] bool is_needed(std::size_t except, const place &p) const noexcept {
    for (std::size_t i = 0; i < moves_.size(); ++i) {
      if (i != except && moves_[i].from.same(p)) {
        return true;
      }
    }
    return false;
  }
  void move_in_two_steps() noexcept {
    for (std::size_t i = 0; i < moves_.size(); ++i) {
      const place from = moves_[i].from;
      if (!from.is_constant()) {
        self().between_instructions();
        self().copy(passed(i), from);
        moves_[i].from = passed(i);
      }
    }
    for (std::size_t i = 0; i < moves_.size(); ++i) {
      const move one = moves_[i];
      self().between_instructions();
      self().copy(one.to, one.from);
    }
    moves_.clear();
  }

  /** @brief Saves what the slow block @p b changes, and takes its arguments. */
  void enter_slow(std::uint32_t b) noexcept {
    for (std::uint32_t left = homes_.changed_by(b); left != 0U; left &= left - 1U) {
      const unsigned r = reloco::trailing_zeros(left);
      self().copy(saved(r), in_register(static_cast<reg>(r)));
    }
    const ir::block_info info = f_.blocks()[b];
    for (std::uint32_t i = 0; i < info.shape.parameter_count; ++i) {
      self().between_instructions();
      self().copy(home(info.first_parameter + i), passed(i));
    }
  }

  /** @brief Moves for the arguments of the target that starts with the operand @p at. */
  void pass_arguments(const ir::instruction &in, std::uint32_t at) noexcept {
    const ir::block_info to = f_.blocks()[word(in, at)];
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
          self().between_instructions();
          self().copy(passed(i), operand(in, std::size_t{s.target} + 2U + i));
        }
        self().note_site(s.site);
      }
      e_.jump(blocks_[word(in, s.target)]);
      self().after_jump();
    }
    stubs_.clear();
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
      const ir::block_info info = f_.blocks()[block_];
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
          self().between_instructions();
          self().instruction(in);
        }
      }
    }
    emit_stubs();
  }

protected:
  encoder &e_;
  const ir::module &m_;
  const ir::function &f_;
  machine_code &out_;
  selection chosen_;
  allocation homes_;
  std::size_t word_bytes_ = sizeof(word_type); ///< Of the stack.
  bool failed_ = false;

private:
  reloco::vector<label> blocks_;
  reloco::vector<move> moves_;
  reloco::vector<stub> stubs_;
  reloco::vector<site> sites_;
  reloco::vector<std::uint32_t> first_site_; ///< By block.
  stack_areas areas_;
  std::size_t passed_at_ = 0; ///< In words, as the next three.
  std::size_t saved_at_ = 0;
  std::size_t own_at_ = 0;
  std::size_t slots_at_ = 0;
  std::uint32_t block_ = none; ///< Being generated.
  std::uint32_t at_ = none;    ///< The instruction being generated.
  std::uint32_t next_block_ = none;
  ir::problem problem_{};
};

/**
 * @brief The code of all functions, one after another, each at a multiple of @p alignment.
 *
 * @p e is an empty encoder. `out_of_range` if something in a function is too far away for its instructions.
 * `generate(e, f, functions, out)` puts @p f at the end of @p e; `functions` has a label for every symbol.
 */
template <class Machine, class Generate>
[[nodiscard]] reloco::expected<machine_code, ir::problem>
try_generate_module(const ir::module &m, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND, arch::arch_id target,
                    std::size_t alignment, typename Machine::encoder e, const Generate &generate) noexcept {
  const ir::problem no_memory{reloco::error::allocation_failed, "out of memory"};
  machine_code out(alloc, target);
  reloco::vector<typename Machine::label> functions(alloc);
  for (std::size_t i = 0; i < m.symbols().size(); ++i) {
    const typename Machine::label l = e.new_label();
    if (!functions.try_push_back(l)) {
      return reloco::unexpected(no_memory);
    }
  }
  for (std::uint32_t i = 0; i < m.symbols().size(); ++i) {
    if (!ir::has_body(m.symbols()[i].kind)) {
      continue;
    }
    e.align(alignment);
    e.bind(functions[i]);
    if (const auto done = generate(e, m.functions()[m.symbols()[i].body], functions, out); !done) {
      return reloco::unexpected(done.error());
    }
  }
  if (const auto finished = e.try_finish(); !finished) {
    if (finished.error() == reloco::error::allocation_failed) {
      return reloco::unexpected(no_memory);
    }
    return reloco::unexpected(ir::problem{reloco::error::out_of_range, "a function is too long for its jumps"});
  }
  for (std::size_t i = 0; i < functions.size(); ++i) {
    const bool there = ir::has_body(m.symbols()[i].kind);
    if (!out.entries.try_push_back(there ? e.position(functions[i]) : machine_code::nowhere)) {
      return reloco::unexpected(no_memory);
    }
  }
  if (!try_list_links(m, out)) {
    return reloco::unexpected(no_memory);
  }
  out.bytes = e.take();
  return out;
}

} // namespace microjit::codegen::detail
