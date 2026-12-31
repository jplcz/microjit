// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file text.ipp
 * @brief Out-of-line bodies for `text.hpp`, which includes this inside `namespace microjit::ir`.
 */

namespace detail {

// The spelling of the operations, in the order of their enumerations.
inline constexpr reloco::array<reloco::string_view, 21> int_op_names{
    {"add", "sub", "mul",  "umulh", "smulh", "udiv", "sdiv", "urem", "srem", "and", "or",
     "xor", "shl", "lshr", "ashr",  "rotl",  "rotr", "umin", "umax", "smin", "smax"}};
inline constexpr reloco::array<reloco::string_view, 6> unary_names{{"neg", "not", "clz", "ctz", "popcnt", "bswap"}};
inline constexpr reloco::array<reloco::string_view, 10> cond_names{
    {"eq", "ne", "ult", "ule", "ugt", "uge", "slt", "sle", "sgt", "sge"}};
inline constexpr reloco::array<reloco::string_view, 4> overflow_names{
    {"sadd_overflow", "ssub_overflow", "smul_overflow", "umul_overflow"}};
inline constexpr reloco::array<reloco::string_view, 34> opcode_names{{"",
                                                                      "",
                                                                      "icmp",
                                                                      "",
                                                                      "add_carry",
                                                                      "sub_borrow",
                                                                      "select",
                                                                      "zext",
                                                                      "sext",
                                                                      "trunc",
                                                                      "ptrtoint",
                                                                      "inttoptr",
                                                                      "ptradd",
                                                                      "ptradd_s",
                                                                      "stack_slot",
                                                                      "load",
                                                                      "store",
                                                                      "detour",
                                                                      "atomic_load",
                                                                      "atomic_store",
                                                                      "atomic_rmw",
                                                                      "atomic_cmpxchg",
                                                                      "fence",
                                                                      "call",
                                                                      "call_indirect",
                                                                      "guard",
                                                                      "src",
                                                                      "br",
                                                                      "br_if",
                                                                      "switch",
                                                                      "ret",
                                                                      "tail_call",
                                                                      "tail_call_indirect",
                                                                      "resume"}};
inline constexpr reloco::array<reloco::string_view, 9> atomic_names{
    {"add", "and", "or", "xor", "xchg", "umin", "umax", "smin", "smax"}};
inline constexpr reloco::array<reloco::string_view, 5> order_names{
    {"relaxed", "acquire", "release", "acq_rel", "seq_cst"}};
inline constexpr reloco::array<type, 8> all_types{
    {type::i1, type::i8, type::i16, type::i32, type::i64, type::f32, type::f64, type::ptr}};
inline constexpr reloco::array<group, 8> all_groups{{group::base, group::long_, group::atomic, group::atomic_long,
                                                     group::float_, group::double_, group::vector, group::fault}};

[[nodiscard]] inline reloco::string_view opcode_name(const instruction &in) noexcept {
  switch (in.op) {
  case opcode::integer:
    return int_op_names[in.sub];
  case opcode::unary:
    return unary_names[in.sub];
  case opcode::overflow:
    return overflow_names[in.sub];
  case opcode::trap:
    return "trap";
  default:
    return opcode_names[static_cast<std::size_t>(in.op)];
  }
}

template <std::size_t N>
[[nodiscard]] reloco::optional<std::uint8_t> index_of(const reloco::array<reloco::string_view, N> &names,
                                                      reloco::string_view name) noexcept {
  for (std::size_t i = 0; i < N && !name.empty(); ++i) {
    if (names[i] == name) {
      return static_cast<std::uint8_t>(i);
    }
  }
  return reloco::nullopt;
}

[[nodiscard]] inline reloco::optional<type> type_named(reloco::string_view name) noexcept {
  for (const type t : all_types) {
    if (type_name(t) == name) {
      return t;
    }
  }
  return reloco::nullopt;
}

/** @brief The operation is written with the type: `add.i32`. */
[[nodiscard]] constexpr bool has_type_suffix(opcode op) noexcept {
  return op <= opcode::ptrtoint || is_access(op) || op == opcode::detour || op == opcode::switch_;
}

// ---------------------------------------------------------------------------------------------------------------------
// Printer
// ---------------------------------------------------------------------------------------------------------------------

inline void print_number(const microfmt::sink &out, std::uint64_t n) noexcept {
  if (n < 10000U) {
    microfmt::format_to(out, "{}", n);
  } else {
    microfmt::format_to(out, "0x{:x}", n);
  }
}

inline void print_types(const microfmt::sink &out, reloco::span<const type> types) noexcept {
  reloco::string_view separator = "";
  for (const type t : types) {
    out.write(separator);
    out.write(type_name(t));
    separator = ", ";
  }
}

inline void print_results(const microfmt::sink &out, reloco::span<const type> types) noexcept {
  if (types.empty()) {
    return;
  }
  out.write(types.size() == 1U ? " -> " : " -> (");
  print_types(out, types);
  out.write(types.size() == 1U ? "" : ")");
}

inline void print_regions(const microfmt::sink &out, const module &m, reloco::string_view what,
                          std::uint64_t mask) noexcept {
  reloco::string_view before = what;
  for (std::size_t i = 0; i < m.regions().size(); ++i) {
    if (((mask >> i) & 1U) != 0U) {
      out.write(before);
      out.write("@");
      out.write(m.name(m.regions()[i]));
      before = ", ";
    }
  }
  if (before != what) {
    out.write(")");
  }
}

inline void print_external(const microfmt::sink &out, const module &m, const symbol_info &s) noexcept {
  out.write("external @");
  out.write(m.name(s));
  out.write("(");
  print_types(out, m.parameters(s.shape));
  out.write(")");
  print_results(out, m.results(s.shape));
  constexpr std::uint64_t all = ~std::uint64_t{0};
  if (s.touches.reads != all || s.touches.writes != all) {
    const std::uint64_t there = reloco::low_bits<std::uint64_t>(static_cast<unsigned>(m.regions().size()));
    if (((s.touches.reads | s.touches.writes) & there) == 0U) {
      out.write(" pure");
    }
    print_regions(out, m, " reads(", s.touches.reads);
    print_regions(out, m, " writes(", s.touches.writes);
  }
  out.write("\n");
}

class RELOCO_OWNER function_printer {
public:
  function_printer(const microfmt::sink &out, const module &m RELOCO_LIFETIMEBOUND,
                   const function &f RELOCO_LIFETIMEBOUND, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : out_(out), m_(m), f_(f), order_(alloc), values_(alloc), blocks_(alloc) {}

  [[nodiscard]] reloco::result<void> try_print(reloco::allocator_ref alloc) noexcept {
    RELOCO_RETURN_IF_ERROR(try_number(alloc));
    const symbol_info &self = m_.symbols()[f_.self().index];
    out_.write(self.kind == symbol_kind::host ? "\nfunc host @" : "\nfunc @");
    out_.write(m_.name(self));
    out_.write("(");
    parameters(f_.blocks()[0]);
    out_.write(")");
    print_results(out_, m_.results(self.shape));
    out_.write(" {\n");
    for (const std::uint32_t b : order_) {
      print_block(b);
    }
    out_.write("}\n");
    return {};
  }

private:
  /** @brief Decides the order of the blocks, and numbers them and the values in it. */
  [[nodiscard]] reloco::result<void> try_number(reloco::allocator_ref alloc) noexcept {
    dominators tree(alloc);
    RELOCO_RETURN_IF_ERROR(tree.try_compute(f_));
    RELOCO_RETURN_IF_ERROR(order_.try_append(tree.layout()));
    for (std::uint32_t b = 0; b < f_.blocks().size(); ++b) {
      if (f_.blocks()[b].kind != block_kind::normal) {
        RELOCO_RETURN_IF_ERROR(order_.try_push_back(b));
      }
    }
    RELOCO_RETURN_IF_ERROR(values_.try_resize(f_.values().size(), 0U));
    RELOCO_RETURN_IF_ERROR(blocks_.try_resize(f_.blocks().size(), 0U));
    std::uint32_t value_number = 0;
    std::uint32_t block_number = 0;
    for (const std::uint32_t b : order_) {
      blocks_[b] = block_number++;
      const block_info &info = f_.blocks()[b];
      for (std::uint32_t i = 0; i < info.shape.parameter_count; ++i) {
        values_[std::size_t{info.first_parameter} + i] = value_number++;
      }
      for (std::uint32_t i = info.first; i != handle<void>::none; i = f_.instructions()[i].next) {
        const instruction &in = f_.instructions()[i];
        for (std::uint32_t k = 0; k < in.result_count; ++k) {
          values_[std::size_t{in.first_result} + k] = value_number++;
        }
      }
    }
    return {};
  }

  void parameters(const block_info &b) const noexcept {
    for (std::uint32_t i = 0; i < b.shape.parameter_count; ++i) {
      const std::uint32_t v = b.first_parameter + i;
      microfmt::format_to(out_, "{}%{}: {}", i == 0U ? "" : ", ", values_[v], type_name(f_.values()[v].of));
    }
  }

  void print_block(std::uint32_t index) const noexcept {
    const block_info &b = f_.blocks()[index];
    out_.write(b.kind == block_kind::exit ? "exit " : b.kind == block_kind::slow ? "slow " : "");
    microfmt::format_to(out_, "^{}", blocks_[index]);
    if (index != 0U && b.shape.parameter_count > 0U) {
      out_.write("(");
      parameters(b);
      out_.write(")");
    }
    print_results(out_, m_.results(b.shape));
    out_.write(":\n");
    for (std::uint32_t i = b.first; i != handle<void>::none; i = f_.instructions()[i].next) {
      print_instruction(f_.instructions()[i]);
    }
  }

  void operand(std::uint32_t v, bool with_type = false) const noexcept {
    const value_info &info = f_.values()[v];
    if (info.kind != value_kind::constant) {
      microfmt::format_to(out_, "%{}", values_[v]);
      return;
    }
    if (with_type) {
      out_.write(type_name(info.of));
      out_.write(" ");
    }
    print_number(out_, f_.constants()[info.definition]);
  }

  void operands(reloco::span<const std::uint32_t> words) const noexcept {
    reloco::string_view separator = "";
    for (const std::uint32_t w : words) {
      out_.write(separator);
      operand(w);
      separator = ", ";
    }
  }

  void arguments(reloco::span<const std::uint32_t> words) const noexcept {
    out_.write("(");
    operands(words);
    out_.write(")");
  }

  /** @brief Prints the target at the start of @p words; the number of words it has. */
  std::size_t target(reloco::span<const std::uint32_t> words) const noexcept {
    microfmt::format_to(out_, "^{}", blocks_[words[0]]);
    const std::size_t count = words[1];
    if (count > 0U) {
      arguments(words.subspan(2, count));
    }
    return 2U + count;
  }

  void access(const instruction &in, reloco::span<const std::uint32_t> words) const noexcept {
    out_.write("@");
    out_.write(m_.name(m_.regions()[words[0]]));
    out_.write(", ");
    std::size_t at = 2;
    while (at < pointer_operand(in.op)) {
      operand(words[at++]);
      out_.write(", ");
    }
    operand(words[at++]);
    const std::uint32_t offset = words[1];
    if (offset != 0U) {
      const bool negative = (offset >> 31U) != 0U;
      out_.write(negative ? " + -" : " + ");
      print_number(out_, negative ? std::uint32_t{0} - offset : offset);
    }
    if (is_atomic(in.op)) {
      out_.write(", ");
      out_.write(order_names[in.sub >> 4U]);
    }
    out_.write(in.flags.contains(attribute::aligned) ? ", aligned" : "");
    out_.write(in.flags.contains(attribute::little) ? ", le" : "");
    out_.write(in.flags.contains(attribute::big) ? ", be" : "");
    out_.write(in.flags.contains(attribute::volatile_) ? ", volatile" : "");
    if (in.flags.contains(attribute::has_slow)) {
      out_.write(", when ");
      operand(words[at++]);
      out_.write(", else ");
      target(words.subspan(at, words.size() - at));
    }
  }

  void print_instruction(const instruction &in) const noexcept {
    for (std::uint32_t k = 0; k < in.result_count; ++k) {
      microfmt::format_to(out_, "{}%{}", k == 0U ? "  " : ", ", values_[std::size_t{in.first_result} + k]);
    }
    out_.write(in.result_count > 0U ? " = " : "  ");
    out_.write(opcode_name(in));
    if (in.op == opcode::icmp) {
      out_.write(".");
      out_.write(cond_names[in.sub]);
    }
    if (in.op == opcode::atomic_rmw) {
      out_.write(".");
      out_.write(atomic_names[in.sub & 0xFU]);
    }
    if (in.op == opcode::fence) {
      out_.write(" ");
      out_.write(order_names[in.sub >> 4U]);
    }
    if (has_type_suffix(in.op)) {
      out_.write(".");
      out_.write(type_name(in.of));
    }
    const reloco::span<const std::uint32_t> words = f_.operands(in);
    if (!words.empty()) {
      out_.write(" ");
    }
    print_operands(in, words);
    out_.write("\n");
  }

  void print_operands(const instruction &in, reloco::span<const std::uint32_t> words) const noexcept {
    switch (in.op) {
    case opcode::zext:
    case opcode::sext:
    case opcode::trunc:
    case opcode::inttoptr:
      operand(words[0], true);
      return;
    case opcode::stack_slot:
      print_number(out_, words[0]);
      out_.write(", align ");
      print_number(out_, words[1]);
      return;
    case opcode::ptradd:
    case opcode::ptradd_s:
      operand(words[0]);
      out_.write(", ");
      operand(words[1], true);
      return;
    case opcode::load:
    case opcode::store:
    case opcode::atomic_load:
    case opcode::atomic_store:
    case opcode::atomic_rmw:
    case opcode::atomic_cmpxchg:
      access(in, words);
      return;
    case opcode::detour:
      operands(words.subspan(0, 2));
      out_.write(", ");
      target(words.subspan(2, words.size() - 2U));
      return;
    case opcode::call:
    case opcode::tail_call:
      out_.write("@");
      out_.write(m_.name(m_.symbols()[words[0]]));
      arguments(words.subspan(1, words.size() - 1U));
      return;
    case opcode::call_indirect:
    case opcode::tail_call_indirect:
      out_.write("@");
      out_.write(m_.name(m_.symbols()[words[0]]));
      out_.write(", ");
      operand(words[words.size() - 1U]);
      arguments(words.subspan(1, words.size() - 2U));
      return;
    case opcode::guard:
      operand(words[0]);
      out_.write(", ");
      target(words.subspan(1, words.size() - 1U));
      return;
    case opcode::source:
      print_number(out_, words[0]);
      return;
    case opcode::br:
      target(words);
      return;
    case opcode::br_if: {
      operand(words[0]);
      out_.write(", ");
      const std::size_t next = 1U + target(words.subspan(1, words.size() - 1U));
      out_.write(", ");
      target(words.subspan(next, words.size() - next));
      return;
    }
    case opcode::switch_: {
      operand(words[0]);
      reloco::string_view before = ", [";
      for (std::size_t at = next_case(words, 1); at < words.size(); at = next_case(words, at)) {
        out_.write(before);
        print_number(out_, case_number(words, at));
        out_.write(": ");
        target(words.subspan(at, words.size() - at));
        before = ", ";
      }
      out_.write(before == ", [" ? ", [], " : "], ");
      target(words.subspan(1, words.size() - 1U));
      return;
    }
    default:
      operands(words);
      return;
    }
  }

  microfmt::sink out_;
  const module &m_;
  const function &f_;
  reloco::vector<std::uint32_t> order_;  ///< Blocks as they are printed.
  reloco::vector<std::uint32_t> values_; ///< The printed number of each value.
  reloco::vector<std::uint32_t> blocks_; ///< The printed number of each block.
};

// ---------------------------------------------------------------------------------------------------------------------
// Parser
// ---------------------------------------------------------------------------------------------------------------------

inline constexpr reloco::array<reloco::string_view, 4> operators{{"->", "=", "+", "-"}};

[[nodiscard]] constexpr microfmt::lexer_rules text_rules() noexcept {
  microfmt::lexer_rules rules;
  rules.operators = operators;
  rules.punctuation = "(){}[],:";
  rules.line_comment = ";";
  rules.identifier_start_extra = "%^@";
  rules.identifier_continue_extra = ".$";
  rules.quotes = "";
  rules.digit_separator = '\0';
  return rules;
}

struct text_site {
  std::uint32_t line = 0;
  std::uint32_t column = 0;
};

[[nodiscard]] constexpr text_site place_of(const microfmt::token &t) noexcept { return text_site{t.line, t.column}; }

[[nodiscard]] inline const char *RELOCO_STATIC_STR describe(reloco::error e) noexcept {
  switch (e) {
  case reloco::error::already_exists:
    return "the name is taken";
  case reloco::error::invalid_argument:
    return "not possible here: a type that the profile does not have, a bad name, or too many";
  default:
    return "out of memory";
  }
}

using name_table = reloco::tree_map<reloco::string_view, std::uint32_t>;

/** @brief Reads what all parts of a text are made of. After the first error, everything it returns is meaningless. */
class RELOCO_OWNER text_reader {
public:
  text_reader(reloco::string_view text RELOCO_LIFETIMEBOUND, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : ts_(text, text_rules()), types_(alloc), results_(alloc), names_(alloc) {}

  [[nodiscard]] bool ok() const noexcept { return !failed_; }
  [[nodiscard]] text_error error() const noexcept { return error_; }
  void fail(text_site at, reloco::error code, const char *RELOCO_STATIC_STR message) noexcept {
    if (!failed_) {
      failed_ = true;
      error_ = text_error{code, message, at.line, at.column};
    }
  }
  void fail(text_site at, const char *RELOCO_STATIC_STR message) noexcept {
    fail(at, reloco::error::invalid_argument, message);
  }
  void fail_here(const char *RELOCO_STATIC_STR message) noexcept { fail(here(), message); }
  void check(const reloco::result<void> &r) noexcept {
    if (!r) {
      fail(here(), r.error(), describe(r.error()));
    }
  }

  [[nodiscard]] text_site here() const noexcept { return place_of(ts_.peek()); }
  [[nodiscard]] microfmt::token peek() const noexcept { return ts_.peek(); }
  microfmt::token next() noexcept { return ts_.next(); }
  [[nodiscard]] bool at_end() const noexcept { return ts_.at_end(); }
  [[nodiscard]] microfmt::token_stream place() const noexcept { return ts_; }
  void go_to(const microfmt::token_stream &place) noexcept { ts_ = place; }

  [[nodiscard]] bool at_word(reloco::string_view word) const noexcept {
    return ts_.check(microfmt::token_kind::identifier, word);
  }
  [[nodiscard]] bool skip_word(reloco::string_view word) noexcept {
    return ts_.skip(microfmt::token_kind::identifier, word);
  }
  [[nodiscard]] bool at_mark(reloco::string_view mark) const noexcept {
    return ts_.check(microfmt::token_kind::punctuation, mark);
  }
  [[nodiscard]] bool skip_mark(reloco::string_view mark) noexcept {
    return ts_.skip(microfmt::token_kind::punctuation, mark);
  }
  [[nodiscard]] bool skip_operator(reloco::string_view op) noexcept { return ts_.skip(microfmt::token_kind::op, op); }
  void expect_mark(reloco::string_view mark, const char *RELOCO_STATIC_STR message) noexcept {
    if (!skip_mark(mark)) {
      fail_here(message);
    }
  }
  void comma() noexcept { expect_mark(",", "expected ','"); }

  /** @brief The next token is a name that starts with @p sigil, one of `%`, `^` and `@`. */
  [[nodiscard]] bool at_name(char sigil) const noexcept { return is_name_token(ts_.peek(), sigil); }
  [[nodiscard]] static bool is_name_token(const microfmt::token &t, char sigil) noexcept {
    return t.kind == microfmt::token_kind::identifier && t.text.size() > 1U && t.text[0] == sigil;
  }
  /** @brief A name, without its sigil. */
  [[nodiscard]] reloco::string_view name(char sigil, const char *RELOCO_STATIC_STR message) noexcept {
    if (!at_name(sigil)) {
      fail_here(message);
      return "";
    }
    return ts_.next().text.substr(1);
  }

  [[nodiscard]] bool at_number() const noexcept {
    return ts_.check(microfmt::token_kind::integer) || ts_.check(microfmt::token_kind::op, "-");
  }

  /** @brief An integer that fits @p bits as an unsigned or a signed number, as its lowest @p bits bits. */
  [[nodiscard]] std::uint64_t number(unsigned bits) noexcept {
    const text_site at = here();
    const bool negative = skip_operator("-");
    if (!ts_.check(microfmt::token_kind::integer)) {
      fail_here("expected an integer");
      return 0;
    }
    microfmt::integer_options options;
    options.radix = 0;
    options.allow_plus = false;
    const auto parsed = microfmt::parse<std::uint64_t>(ts_.next().text, options);
    const std::uint64_t mask = reloco::low_bits<std::uint64_t>(bits);
    const std::uint64_t most = negative ? (mask >> 1U) + 1U : mask;
    if (!parsed || parsed.value() > most) {
      fail(at, "the number does not fit");
      return 0;
    }
    return (negative ? 0U - parsed.value() : parsed.value()) & mask;
  }

  [[nodiscard]] type type_word() noexcept {
    const reloco::optional<type> t = type_named(ts_.peek().text);
    if (!t) {
      fail_here("expected a type");
      return type::i32;
    }
    ts_.next();
    return t.value();
  }

  /** @brief `(` types `)`, or with names `(%a: i32, ...)`; see `types` and `names`. */
  void parameters(bool named) noexcept {
    types_.clear();
    names_.clear();
    expect_mark("(", "expected '('");
    if (skip_mark(")")) {
      return;
    }
    while (ok()) {
      if (named) {
        if (!at_name('%')) {
          fail_here("expected the name of a parameter");
          return;
        }
        const auto kept = names_.try_push_back(ts_.next());
        check(kept);
        expect_mark(":", "expected ':'");
      }
      const type t = type_word();
      const auto added = types_.try_push_back(t);
      check(added);
      if (!skip_mark(",")) {
        expect_mark(")", "expected ',' or ')'");
        return;
      }
    }
  }
  void no_parameters() noexcept {
    types_.clear();
    names_.clear();
  }

  /** @brief Nothing, `-> type` or `-> (types)`; see `results`. */
  void result_types() noexcept {
    results_.clear();
    if (!skip_operator("->")) {
      return;
    }
    if (!skip_mark("(")) {
      const type t = type_word();
      const auto added = results_.try_push_back(t);
      check(added);
      return;
    }
    while (ok()) {
      const type t = type_word();
      const auto added = results_.try_push_back(t);
      check(added);
      if (!skip_mark(",")) {
        expect_mark(")", "expected ',' or ')'");
        return;
      }
    }
  }

  [[nodiscard]] reloco::span<const type> types() const noexcept RELOCO_LIFETIMEBOUND { return types_; }
  [[nodiscard]] reloco::span<const type> results() const noexcept RELOCO_LIFETIMEBOUND { return results_; }
  [[nodiscard]] std::size_t name_count() const noexcept { return names_.size(); }
  [[nodiscard]] microfmt::token name_at(std::size_t i) const noexcept { return names_[i]; }

private:
  microfmt::token_stream ts_;
  reloco::vector<type> types_;
  reloco::vector<type> results_;
  reloco::vector<microfmt::token> names_;
  bool failed_ = false;
  text_error error_{};
};

/** @brief `name.number { + group }` after the word `profile`. */
struct text_profile {
  profile base{};
  group_set extra{};
};

[[nodiscard]] inline text_profile read_profile(text_reader &in) noexcept {
  text_profile read;
  const microfmt::token t = in.next();
  const std::size_t dot = t.text.rfind('.');
  if (t.kind != microfmt::token_kind::identifier || dot == reloco::string_view::npos) {
    in.fail(place_of(t), "expected a profile, such as application.1");
    return read;
  }
  const auto number = microfmt::parse<std::uint32_t>(t.text.substr(dot + 1U));
  const reloco::optional<profile> found =
      number ? find_profile(t.text.substr(0, dot), number.value()) : reloco::optional<profile>();
  if (!found) {
    in.fail(place_of(t), "unknown profile");
    return read;
  }
  read.base = found.value();
  while (in.ok() && in.skip_operator("+")) {
    const microfmt::token wanted = in.next();
    group_set matching;
    for (const group g : all_groups) {
      if (group_name(g) == wanted.text) {
        matching = g;
      }
    }
    if (matching == group_set{} || !(read.base.required | read.base.optional).contains(matching)) {
      in.fail(place_of(wanted), "the profile does not have this group");
    }
    read.extra |= matching;
  }
  return read;
}

[[nodiscard]] inline reloco::optional<region> find_region(const module &m, reloco::string_view name) noexcept {
  for (std::uint32_t i = 0; i < m.regions().size(); ++i) {
    if (m.name(m.regions()[i]) == name) {
      return region{i};
    }
  }
  return reloco::nullopt;
}

[[nodiscard]] inline region read_region(text_reader &in, const module &m) noexcept {
  const text_site at = in.here();
  const reloco::optional<region> found = find_region(m, in.name('@', "expected the name of a region"));
  if (!found) {
    in.fail(at, "unknown region");
    return {};
  }
  return found.value();
}

[[nodiscard]] inline std::uint64_t read_region_set(text_reader &in, const module &m) noexcept {
  std::uint64_t mask = 0;
  in.expect_mark("(", "expected '('");
  while (in.ok()) {
    const region r = read_region(in, m);
    mask |= in.ok() ? std::uint64_t{1} << (r.index & 63U) : 0U;
    if (!in.skip_mark(",")) {
      in.expect_mark(")", "expected ',' or ')'");
      break;
    }
  }
  return mask;
}

[[nodiscard]] inline effects read_effects(text_reader &in, const module &m) noexcept {
  effects touches;
  if (in.skip_word("pure")) {
    return effects{0, 0};
  }
  bool any = false;
  std::uint64_t reads = 0;
  std::uint64_t writes = 0;
  while (in.ok() && (in.at_word("reads") || in.at_word("writes"))) {
    any = true;
    const bool is_read = in.next().text == "reads";
    (is_read ? reads : writes) |= read_region_set(in, m);
  }
  return any ? effects{reads, writes} : touches;
}

inline void declare_region(text_reader &in, module &m) noexcept {
  const text_site at = in.here();
  const reloco::string_view name = in.name('@', "expected the name of a region");
  const region_kind kind = in.skip_word("readonly")  ? region_kind::read_only
                           : in.skip_word("private") ? region_kind::private_
                                                     : region_kind::shared;
  if (!in.ok()) {
    return;
  }
  const reloco::optional<region> there = find_region(m, name);
  if (there) {
    if (m.regions()[there.value().index].kind != kind) {
      in.fail(at, "the region was declared differently before");
    }
    return;
  }
  const reloco::result<region> added = m.try_add_region(name, kind);
  if (!added) {
    in.fail(at, added.error(), describe(added.error()));
  }
}

/** @brief An external, or the head of a function. Names go to @p symbols. */
inline void declare_symbol(text_reader &in, module &m, name_table &symbols, bool external) noexcept {
  const symbol_kind kind = !external && in.skip_word("host") ? symbol_kind::host : symbol_kind::internal;
  const text_site at = in.here();
  const reloco::string_view name = in.name('@', "expected the name of a function");
  in.parameters(!external);
  in.result_types();
  const effects touches = external ? read_effects(in, m) : effects{};
  if (!in.ok()) {
    return;
  }
  const reloco::result<symbol> added = external ? m.try_add_external(name, in.types(), in.results(), touches)
                                                : m.try_add_function(name, in.types(), in.results(), kind);
  if (!added) {
    in.fail(at, added.error(), describe(added.error()));
    return;
  }
  const auto listed = symbols.try_insert(name, added.value().index);
  if (!listed) {
    in.fail(at, listed.error(), describe(listed.error()));
  }
}

struct link_text {
  text_site at{};
  reloco::string_view name;
  text_site resolver_at{};
  reloco::string_view resolver;
};

[[nodiscard]] inline link_text read_link(text_reader &in) noexcept {
  link_text l;
  l.at = in.here();
  l.name = in.name('@', "expected the name of a link");
  if (!in.skip_operator("=")) {
    in.fail_here("expected '='");
  }
  l.resolver_at = in.here();
  l.resolver = in.name('@', "expected the name of a function");
  return l;
}

/** @brief After all functions, since a resolver may come later in the text. */
inline void declare_link(text_reader &in, module &m, name_table &symbols, const link_text &l) noexcept {
  const reloco::optional<symbol> resolver = m.find(l.resolver);
  if (!resolver || m.symbols()[resolver.value().index].kind != symbol_kind::internal) {
    in.fail(l.resolver_at, "a link needs an internal function");
    return;
  }
  const reloco::result<symbol> added = m.try_add_link(l.name, resolver.value());
  if (!added) {
    in.fail(l.at, added.error(), describe(added.error()));
    return;
  }
  const auto listed = symbols.try_insert(l.name, added.value().index);
  if (!listed) {
    in.fail(l.at, listed.error(), describe(listed.error()));
  }
}

/** @brief First pass: everything but the bodies, so that these can refer to what comes later. */
inline void read_declarations(text_reader &in, module &m, name_table &symbols,
                              reloco::allocator_ref alloc RELOCO_LIFETIME_CAPTURE_BY(symbols)) noexcept {
  reloco::vector<link_text> links(alloc);
  while (in.ok() && !in.at_end()) {
    if (in.skip_word("region")) {
      declare_region(in, m);
    } else if (in.skip_word("external")) {
      declare_symbol(in, m, symbols, true);
    } else if (in.skip_word("func")) {
      declare_symbol(in, m, symbols, false);
      in.expect_mark("{", "expected '{'");
      while (in.ok() && !in.skip_mark("}")) {
        if (in.at_end()) {
          in.fail_here("expected '}'");
        }
        in.next();
      }
    } else if (in.skip_word("link")) {
      const link_text l = read_link(in);
      in.check(links.try_push_back(l));
    } else {
      in.fail_here("expected region, external, link or func");
    }
  }
  for (std::size_t i = 0; i < links.size() && in.ok(); ++i) {
    declare_link(in, m, symbols, links[i]);
  }
}

/** @brief Second pass: the body of one function. */
class RELOCO_OWNER body_reader {
public:
  body_reader(text_reader &in RELOCO_LIFETIMEBOUND, builder &build RELOCO_LIFETIMEBOUND,
              const name_table &symbols RELOCO_LIFETIMEBOUND, reloco::allocator_ref alloc RELOCO_LIFETIMEBOUND) noexcept
      : in_(in), build_(build), symbols_(symbols), values_(alloc), blocks_(alloc), block_sites_(alloc), sites_(alloc),
        results_(alloc), list_(alloc), first_list_(alloc), cases_(alloc) {}

  /** @brief Reads from after the head of the function, whose parameters `in` has read last, to after its `}`. */
  void read() noexcept {
    define_parameters(block{0});
    in_.expect_mark("{", "expected '{'");
    const microfmt::token_stream start = in_.place();
    while (in_.ok() && !in_.at_mark("}") && !in_.at_end()) {
      if (at_block()) {
        declare_block();
      } else {
        in_.next();
      }
    }
    if (!in_.ok()) {
      return;
    }
    in_.go_to(start);
    if (!at_block()) {
      in_.fail_here("expected a block");
    }
    std::uint32_t current = 0;
    while (in_.ok() && !in_.skip_mark("}")) {
      if (in_.at_end()) {
        in_.fail_here("expected '}'");
      } else if (at_block()) {
        block_head();
        build_.switch_to(block{current});
        if (current != 0U) {
          define_parameters(block{current});
        }
        ++current;
      } else {
        instruction();
      }
    }
    finish();
  }

private:
  enum class access_kind : std::uint8_t { load, store };

  void finish() noexcept {
    if (!in_.ok()) {
      return;
    }
    const auto done = build_.finish();
    if (done) {
      return;
    }
    const problem p = done.error();
    text_site at = in_.here();
    if (p.instruction_index < sites_.size()) {
      at = sites_[p.instruction_index];
    } else if (p.block_index < block_sites_.size()) {
      at = block_sites_[p.block_index];
    }
    in_.fail(at, p.code, p.message);
  }

  /** @brief A block starts here: `exit`, `slow`, `^name:`, `^name(%` name `:` or `^name():`. */
  [[nodiscard]] bool at_block() const noexcept {
    if (in_.at_word("exit") || in_.at_word("slow")) {
      return true;
    }
    if (!in_.at_name('^')) {
      return false;
    }
    using microfmt::token_kind;
    microfmt::token_stream ahead = in_.place();
    ahead.next();
    if (ahead.skip(token_kind::punctuation, "(")) {
      const bool closes = ahead.check(token_kind::punctuation, ")");
      if (!closes && !text_reader::is_name_token(ahead.peek(), '%')) {
        return false;
      }
      ahead.next();
    }
    return ahead.check(token_kind::punctuation, ":");
  }

  struct head {
    block_kind kind = block_kind::normal;
    reloco::string_view name{};
    text_site at{};
  };

  head block_head() noexcept {
    head h;
    h.at = in_.here();
    if (in_.skip_word("exit")) {
      h.kind = block_kind::exit;
    } else if (in_.skip_word("slow")) {
      h.kind = block_kind::slow;
    }
    h.name = in_.name('^', "expected the name of a block");
    if (in_.at_mark("(")) {
      in_.parameters(true);
    } else {
      in_.no_parameters();
    }
    in_.result_types();
    in_.expect_mark(":", "expected ':'");
    return h;
  }

  void declare_block() noexcept {
    const head h = block_head();
    const auto index = static_cast<std::uint32_t>(block_sites_.size());
    if (!in_.ok()) {
      return;
    }
    if (index != 0U) {
      static_cast<void>(build_.add_block(h.kind, in_.types(), in_.results()));
      check_builder(h.at);
    } else if (h.kind != block_kind::normal || !in_.types().empty() || !in_.results().empty()) {
      in_.fail(h.at, "the first block is a normal one without parameters");
    }
    const auto kept = block_sites_.try_push_back(h.at);
    in_.check(kept);
    const auto named = blocks_.try_insert(h.name, index);
    if (!named) {
      in_.fail(h.at, named.error(), describe(named.error()));
    }
  }

  /** @brief Gives the value @p v the name of @p t. */
  void define(const microfmt::token &t, value v) noexcept {
    if (!in_.ok()) {
      return;
    }
    const auto added = values_.try_insert(t.text.substr(1), v.index);
    if (!added) {
      in_.fail(place_of(t), added.error(), describe(added.error()));
    }
  }

  void define_parameters(block b) noexcept {
    for (std::uint32_t i = 0; i < in_.name_count() && in_.ok(); ++i) {
      const value v = build_.parameter(b, i);
      define(in_.name_at(i), v);
    }
  }

  void check_builder(text_site at) noexcept {
    if (!build_.ok()) {
      const problem p = build_.first_problem();
      in_.fail(at, p.code, p.message);
    }
  }

  // --- Operands ---

  /** @brief A value that has been defined, of any type. */
  [[nodiscard]] value named_value() noexcept {
    const text_site at = in_.here();
    const auto found = values_.try_at(in_.name('%', "expected a value"));
    if (!found) {
      in_.fail(at, "the value has not been defined before");
      return {};
    }
    return value{found.value()};
  }

  [[nodiscard]] value constant(type t) noexcept {
    const text_site at = in_.here();
    const bool is_negative = in_.peek().kind == microfmt::token_kind::op;
    if (is_negative && !is_integer(t)) {
      in_.fail(at, "a negative number needs an integer type");
      return {};
    }
    const unsigned bits = is_integer(t) ? integer_bits(t) : t == type::f32 ? 32U : 64U;
    const std::uint64_t n = in_.number(bits);
    if (!in_.ok()) {
      return {};
    }
    const value v = build_.constant(t, n);
    check_builder(at);
    return v;
  }

  [[nodiscard]] value operand(type t) noexcept {
    const text_site at = in_.here();
    if (in_.at_number()) {
      return constant(t);
    }
    const value v = operand();
    if (in_.ok() && build_.type_of(v) != t) {
      in_.fail(at, "the value has another type");
    }
    return v;
  }

  /** @brief An operand that brings its type: a value, or a type and a constant. */
  [[nodiscard]] value operand() noexcept {
    const reloco::optional<type> t = type_named(in_.peek().text);
    if (!t) {
      return named_value();
    }
    in_.next();
    return constant(t.value());
  }

  /** @brief `(` values of these types `)`; see `values`. */
  void arguments(signature shape) noexcept {
    in_.expect_mark("(", "expected '('");
    values(shape.first, shape.parameter_count);
    in_.expect_mark(")", "expected ')' after the arguments");
  }

  /** @brief Values, with commas between, of the @p count types that start at @p first in the module, into `list_`. */
  void values(std::uint32_t first, std::uint32_t count) noexcept {
    list_.clear();
    for (std::uint32_t i = 0; i < count && in_.ok(); ++i) {
      if (i > 0U) {
        in_.comma();
      }
      const signature one{first + i, 1, 0};
      const type t = build_.owner().parameters(one)[0];
      const value v = operand(t);
      const auto added = list_.try_push_back(v);
      in_.check(added);
    }
  }

  /** @brief A block and its arguments, which go into `list_`. */
  [[nodiscard]] block target() noexcept {
    list_.clear();
    const text_site at = in_.here();
    const auto found = blocks_.try_at(in_.name('^', "expected a block"));
    if (!found) {
      in_.fail(at, "unknown block");
      return {};
    }
    const block b{found.value()};
    const signature shape = build_.built().blocks()[b.index].shape;
    if (b.index == 0U) {
      in_.fail(at, "the entry block cannot be a target");
    } else if (shape.parameter_count > 0U || in_.at_mark("(")) {
      arguments(shape);
    }
    return b;
  }

  /** @brief A function and its arguments, which go into `list_`. With @p indirect, `address_` comes in between. */
  [[nodiscard]] symbol callee(bool indirect) noexcept {
    const text_site at = in_.here();
    const reloco::string_view name = in_.name('@', "expected the name of a function");
    if (!in_.ok()) {
      return {};
    }
    const auto found = symbols_.try_at(name);
    const reloco::optional<symbol> known = found ? symbol{found.value()} : build_.owner().find(name);
    if (!known) {
      in_.fail(at, "unknown function");
      return {};
    }
    if (indirect) {
      in_.comma();
      address_ = operand(type::ptr);
    }
    const signature shape = build_.owner().symbols()[known.value().index].shape;
    arguments(shape);
    return known.value();
  }

  // --- Instructions ---

  struct switch_case {
    std::uint64_t number = 0;
    block to{};
    std::size_t first = 0; ///< Of its arguments in `first_list_`.
    std::size_t count = 0;
  };

  /** @brief `name`, `name.type` or `name.word.type`. */
  struct operation {
    reloco::string_view name{};
    reloco::string_view word{};
    reloco::optional<type> of{};
    bool well_formed = true;
  };

  [[nodiscard]] static operation split(reloco::string_view text RELOCO_LIFETIMEBOUND) noexcept {
    operation op;
    const std::size_t dot = text.find('.');
    if (dot == reloco::string_view::npos) {
      op.name = text;
      return op;
    }
    op.name = text.substr(0, dot);
    const reloco::string_view rest = text.substr(dot + 1U);
    const std::size_t second = rest.find('.');
    if (second != reloco::string_view::npos) {
      op.word = rest.substr(0, second);
    }
    op.of = type_named(second == reloco::string_view::npos ? rest : rest.substr(second + 1U));
    op.well_formed = op.of.has_value();
    return op;
  }

  void instruction() noexcept {
    const text_site at = in_.here();
    results_.clear();
    while (in_.ok() && in_.at_name('%')) {
      const auto kept = results_.try_push_back(in_.next());
      in_.check(kept);
      if (!in_.skip_mark(",")) {
        if (!in_.skip_operator("=")) {
          in_.fail_here("expected '='");
        }
        break;
      }
      if (!in_.at_name('%')) {
        in_.fail_here("expected the name of a result");
      }
    }
    if (!in_.ok()) {
      return;
    }
    const microfmt::token word = in_.peek();
    if (word.kind != microfmt::token_kind::identifier) {
      in_.fail_here("expected an operation");
      return;
    }
    in_.next();
    const operation op = split(word.text);
    const auto first = static_cast<std::uint32_t>(build_.built().values().size());
    const std::size_t count = build_.built().instructions().size();
    if (!op.well_formed || !(op.of ? typed(op, op.of.value()) : untyped(op))) {
      in_.fail(place_of(word), "unknown operation, or not with this type");
    }
    check_builder(at);
    if (!in_.ok() || build_.built().instructions().size() != count + 1U) {
      in_.fail(at, "unknown operation");
      return;
    }
    const auto kept = sites_.try_push_back(at);
    in_.check(kept);
    define_results(first, count);
  }

  void define_results(std::uint32_t first, std::size_t index) noexcept {
    // Constants may have been added before the results, which are at the end.
    const std::uint32_t begin = build_.built().instructions()[index].first_result;
    const std::uint32_t count = build_.built().instructions()[index].result_count;
    if (begin < first || count != results_.size()) {
      in_.fail(sites_[index], "the operation has another number of results");
      return;
    }
    for (std::uint32_t i = 0; i < count; ++i) {
      const microfmt::token t = results_[i];
      define(t, value{begin + i});
    }
  }

  /** @brief Operations with a type. False if there is none like this. */
  [[nodiscard]] bool typed(const operation &op, type t) noexcept {
    if (op.name == "icmp") {
      const reloco::optional<std::uint8_t> cond = index_of(cond_names, op.word);
      if (!cond) {
        return false;
      }
      const value a = operand(t);
      in_.comma();
      const value b = operand(t);
      static_cast<void>(build_.icmp(static_cast<int_cond>(cond.value()), a, b));
      return true;
    }
    if (op.name == "atomic_rmw") {
      const reloco::optional<std::uint8_t> which = index_of(atomic_names, op.word);
      if (which) {
        atomic(opcode::atomic_rmw, static_cast<atomic_op>(which.value()), t);
      }
      return which.has_value();
    }
    return op.word.empty() && (arithmetic(op.name, t) || conversion(op.name, t) || other_typed(op.name, t));
  }

  [[nodiscard]] bool arithmetic(reloco::string_view name, type t) noexcept {
    const reloco::optional<std::uint8_t> binary = index_of(int_op_names, name);
    const reloco::optional<std::uint8_t> unary = index_of(unary_names, name);
    const reloco::optional<std::uint8_t> overflow = index_of(overflow_names, name);
    const bool carries = name == "add_carry";
    if (!binary && !unary && !overflow && !carries && name != "sub_borrow") {
      return false;
    }
    const value a = operand(t);
    if (unary) {
      static_cast<void>(build_.unary(static_cast<int_unary_op>(unary.value()), a));
      return true;
    }
    in_.comma();
    const value b = operand(t);
    if (binary) {
      static_cast<void>(build_.integer(static_cast<int_op>(binary.value()), a, b));
      return true;
    }
    if (overflow) {
      static_cast<void>(build_.overflow(static_cast<overflow_op>(overflow.value()), a, b));
      return true;
    }
    in_.comma();
    const value c = operand(type::i1);
    static_cast<void>(carries ? build_.add_carry(a, b, c) : build_.sub_borrow(a, b, c));
    return true;
  }

  [[nodiscard]] bool conversion(reloco::string_view name, type t) noexcept {
    if (name == "ptrtoint") {
      const value pointer = operand(type::ptr);
      static_cast<void>(build_.ptrtoint(t, pointer));
      return true;
    }
    if (name != "zext" && name != "sext" && name != "trunc") {
      return false;
    }
    const value a = operand();
    static_cast<void>(name == "zext" ? build_.zext(t, a) : name == "sext" ? build_.sext(t, a) : build_.trunc(t, a));
    return true;
  }

  [[nodiscard]] bool other_typed(reloco::string_view name, type t) noexcept {
    if (name == "load" || name == "store") {
      access(name == "load" ? access_kind::load : access_kind::store, t);
      return true;
    }
    for (const opcode op : {opcode::atomic_load, opcode::atomic_store, opcode::atomic_cmpxchg}) {
      if (name == opcode_names[static_cast<std::size_t>(op)]) {
        atomic(op, atomic_op::add, t);
        return true;
      }
    }
    if (name == "switch") {
      many_ways(t);
      return true;
    }
    if (name != "select" && name != "detour") {
      return false;
    }
    const value condition = operand(type::i1);
    in_.comma();
    const value a = operand(t);
    in_.comma();
    if (name == "select") {
      const value b = operand(t);
      static_cast<void>(build_.select(condition, a, b));
      return true;
    }
    const block slow = target();
    static_cast<void>(build_.detour(condition, a, slow, span_of(list_)));
    return true;
  }

  void pointer(address &to) noexcept {
    to.base = operand(type::ptr);
    if (in_.skip_operator("+")) {
      to.offset = static_cast<std::int32_t>(static_cast<std::uint32_t>(in_.number(32)));
    }
  }
  /** @brief What follows the condition of an access: the slow block. */
  [[nodiscard]] block otherwise() noexcept {
    in_.comma();
    if (!in_.skip_word("else")) {
      in_.fail_here("expected 'else'");
    }
    return target();
  }

  [[nodiscard]] memory_order order() noexcept {
    for (std::size_t i = 0; i < order_names.size(); ++i) {
      if (in_.skip_word(order_names[i])) {
        return static_cast<memory_order>(i);
      }
    }
    in_.fail_here("expected relaxed, acquire, release, acq_rel or seq_cst");
    return memory_order::seq_cst;
  }

  void atomic(opcode op, atomic_op change, type t) noexcept {
    address at;
    at.where = read_region(in_, build_.owner());
    in_.comma();
    reloco::array<value, 2> given{};
    for (std::size_t k = 2; k < pointer_operand(op); ++k) {
      given[k - 2U] = operand(t);
      in_.comma();
    }
    pointer(at);
    in_.comma();
    const memory_order o = order();
    value condition;
    block slow;
    if (in_.ok() && in_.skip_mark(",")) {
      if (!in_.skip_word("when")) {
        in_.fail_here("expected 'when'");
      }
      condition = operand(type::i1);
      slow = otherwise();
    }
    if (!in_.ok()) {
      return;
    }
    if (slow.valid()) {
      atomic_with_slow(op, change, t, at, o, given, condition, slow);
    } else if (op == opcode::atomic_load) {
      static_cast<void>(build_.atomic_load(t, at, o));
    } else if (op == opcode::atomic_store) {
      build_.atomic_store(given[0], at, o);
    } else if (op == opcode::atomic_rmw) {
      build_.atomic_rmw(change, given[0], at, o);
    } else {
      build_.atomic_cmpxchg(given[0], given[1], at, o);
    }
  }
  void atomic_with_slow(opcode op, atomic_op change, type t, const address &at, memory_order o,
                        const reloco::array<value, 2> &given, value condition, block slow) noexcept {
    if (op == opcode::atomic_load) {
      static_cast<void>(build_.atomic_load(t, at, o, condition, slow, span_of(list_)));
    } else if (op == opcode::atomic_store) {
      build_.atomic_store(given[0], at, o, condition, slow, span_of(list_));
    } else if (op == opcode::atomic_rmw) {
      build_.atomic_rmw(change, given[0], at, o, condition, slow, span_of(list_));
    } else {
      build_.atomic_cmpxchg(given[0], given[1], at, o, condition, slow, span_of(list_));
    }
  }

  void access(access_kind kind, type t) noexcept {
    address to;
    to.where = read_region(in_, build_.owner());
    in_.comma();
    value stored;
    if (kind == access_kind::store) {
      stored = operand(t);
      in_.comma();
    }
    pointer(to);
    value condition;
    block slow;
    while (in_.ok() && in_.skip_mark(",")) {
      if (in_.skip_word("when")) {
        condition = operand(type::i1);
        slow = otherwise();
        break;
      }
      to.flags |= attribute_word();
    }
    if (!in_.ok()) {
      return;
    }
    if (kind == access_kind::load) {
      static_cast<void>(slow.valid() ? build_.load(t, to, condition, slow, span_of(list_)) : build_.load(t, to));
    } else if (slow.valid()) {
      build_.store(stored, to, condition, slow, span_of(list_));
    } else {
      build_.store(stored, to);
    }
  }

  [[nodiscard]] attributes attribute_word() noexcept {
    if (in_.skip_word("aligned")) {
      return attribute::aligned;
    }
    if (in_.skip_word("le")) {
      return attribute::little;
    }
    if (in_.skip_word("be")) {
      return attribute::big;
    }
    if (in_.skip_word("volatile")) {
      return attribute::volatile_;
    }
    in_.fail_here("expected aligned, le, be, volatile or when");
    return {};
  }

  /** @brief Operations without a type. False if there is none like this. */
  [[nodiscard]] bool untyped(const operation &op) noexcept { return values_and_calls(op.name) || control(op.name); }

  [[nodiscard]] bool values_and_calls(reloco::string_view name) noexcept {
    if (name == "ptradd" || name == "ptradd_s") {
      const value pointer = operand(type::ptr);
      in_.comma();
      const value index = operand();
      static_cast<void>(name == "ptradd" ? build_.ptradd(pointer, index) : build_.ptradd_s(pointer, index));
      return true;
    }
    if (name == "fence") {
      const memory_order o = order();
      build_.fence(o);
      return true;
    }
    if (name == "inttoptr") {
      const value number = operand();
      static_cast<void>(build_.inttoptr(number));
      return true;
    }
    if (name == "stack_slot") {
      const auto size = static_cast<std::uint32_t>(in_.number(32));
      in_.comma();
      if (!in_.skip_word("align")) {
        in_.fail_here("expected align");
        return true;
      }
      const auto alignment = static_cast<std::uint32_t>(in_.number(32));
      static_cast<void>(build_.stack_slot(size, alignment));
      return true;
    }
    if (name == "call") {
      const symbol to = callee(false);
      build_.call(to, span_of(list_));
      return true;
    }
    if (name == "tail_call") {
      const symbol to = callee(false);
      build_.tail_call(to, span_of(list_));
      return true;
    }
    if (name == "call_indirect" || name == "tail_call_indirect") {
      const symbol like = callee(true);
      if (name == "call_indirect") {
        build_.call_indirect(like, address_, span_of(list_));
      } else {
        build_.tail_call_indirect(like, address_, span_of(list_));
      }
      return true;
    }
    if (name == "src") {
      build_.source(static_cast<std::uint32_t>(in_.number(32)));
      return true;
    }
    return false;
  }

  [[nodiscard]] bool control(reloco::string_view name) noexcept {
    if (name == "guard") {
      const value condition = operand(type::i1);
      in_.comma();
      const block to = target();
      build_.guard(condition, to, span_of(list_));
      return true;
    }
    if (name == "br") {
      const block to = target();
      build_.br(to, span_of(list_));
      return true;
    }
    if (name == "br_if") {
      const value condition = operand(type::i1);
      in_.comma();
      const block then = target();
      std::swap(list_, first_list_);
      in_.comma();
      const block otherwise = target();
      build_.br_if(condition, then, span_of(first_list_), otherwise, span_of(list_));
      return true;
    }
    if (name == "ret") {
      const symbol self = build_.built().self();
      returned(build_.owner().symbols()[self.index].shape);
      build_.ret(span_of(list_));
      return true;
    }
    if (name == "resume") {
      returned(build_.built().blocks()[build_.current().index].shape);
      build_.resume(span_of(list_));
      return true;
    }
    if (name == "trap") {
      build_.trap();
      return true;
    }
    return false;
  }

  /** @brief The cases come before what is written first in memory, so they are kept. */
  void many_ways(type t) noexcept {
    const value v = operand(t);
    in_.comma();
    in_.expect_mark("[", "expected '['");
    cases_.clear();
    first_list_.clear();
    while (in_.ok() && !in_.skip_mark("]")) {
      if (!cases_.empty()) {
        in_.comma();
      }
      switch_case one;
      one.number = in_.number(is_integer(t) ? integer_bits(t) : 64U);
      in_.expect_mark(":", "expected ':'");
      one.to = target();
      one.first = first_list_.size();
      one.count = list_.size();
      const auto passed = first_list_.try_append(span_of(list_));
      in_.check(passed);
      const auto added = cases_.try_push_back(one);
      in_.check(added);
    }
    in_.comma();
    const block otherwise = target();
    build_.begin_switch(v, otherwise, span_of(list_));
    for (const switch_case &each : cases_) {
      build_.add_case(each.number, each.to, span_of(first_list_).subspan(each.first, each.count));
    }
    build_.end_switch();
  }

  void returned(signature shape) noexcept { values(shape.first + shape.parameter_count, shape.result_count); }

  [[nodiscard]] static reloco::span<const value> span_of(const reloco::vector<value> &v RELOCO_LIFETIMEBOUND) noexcept {
    return v;
  }

  text_reader &in_;
  builder &build_;
  const name_table &symbols_;
  name_table values_;
  name_table blocks_;
  reloco::vector<text_site> block_sites_;
  reloco::vector<text_site> sites_; ///< Of each instruction.
  reloco::vector<microfmt::token> results_;
  value address_;                    ///< Of an indirect call.
  reloco::vector<value> list_;       ///< The arguments read last.
  reloco::vector<value> first_list_; ///< Those before, for `br_if` and `switch`.
  reloco::vector<switch_case> cases_;
};

/** @brief Second pass over the whole text. */
inline void read_bodies(text_reader &in, module &m, const name_table &symbols, reloco::allocator_ref alloc) noexcept {
  while (in.ok() && !in.at_end()) {
    if (!in.skip_word("func")) {
      in.next(); // the declarations have been read
      continue;
    }
    static_cast<void>(in.skip_word("host"));
    const auto self = symbols.try_at(in.name('@', "expected the name of a function"));
    in.parameters(true);
    in.result_types();
    if (!self || !in.ok()) {
      return;
    }
    builder build(m, symbol{self.value()});
    body_reader body(in, build, symbols, alloc);
    body.read();
  }
}

[[nodiscard]] inline reloco::expected<void, text_error> read_module(text_reader &in, module &m,
                                                                    reloco::allocator_ref alloc) noexcept {
  const microfmt::token_stream start = in.place();
  name_table symbols(alloc);
  read_declarations(in, m, symbols, alloc);
  if (in.ok()) {
    in.go_to(start);
    read_bodies(in, m, symbols, alloc);
  }
  if (!in.ok()) {
    return reloco::unexpected(in.error());
  }
  return {};
}

} // namespace detail

MICROJIT_API reloco::result<void> try_print(const microfmt::sink &out, const module &m,
                                            reloco::allocator_ref alloc) noexcept {
  const profile &p = m.written_for();
  microfmt::format_to(out, "profile {}.{}", p.name, p.number);
  for (const group g : detail::all_groups) {
    if (m.groups().contains(g) && !p.required.contains(g)) {
      microfmt::format_to(out, " + {}", group_name(g));
    }
  }
  out.write("\n\n");
  for (const region_info &r : m.regions()) {
    microfmt::format_to(out, "region @{}{}\n", m.name(r),
                        r.kind == region_kind::read_only  ? " readonly"
                        : r.kind == region_kind::private_ ? " private"
                                                          : "");
  }
  for (const symbol_info &s : m.symbols()) {
    if (s.kind == symbol_kind::external) {
      detail::print_external(out, m, s);
      continue;
    }
    if (s.kind == symbol_kind::link) {
      continue;
    }
    const function &f = m.functions()[s.body];
    const auto fine = verify(m, f, alloc);
    if (!fine) {
      return reloco::unexpected(fine.error().code);
    }
    detail::function_printer printer(out, m, f, alloc);
    RELOCO_RETURN_IF_ERROR(printer.try_print(alloc));
  }
  for (const symbol_info &s : m.symbols()) {
    if (s.kind == symbol_kind::link) {
      microfmt::format_to(out, "\nlink @{} = @{}\n", m.name(s), m.name(m.symbols()[s.body]));
    }
  }
  return {};
}

MICROJIT_API reloco::expected<module, text_error> parse(reloco::string_view text, reloco::allocator_ref alloc,
                                                        limits most) noexcept {
  detail::text_reader in(text, alloc);
  if (!in.skip_word("profile")) {
    in.fail_here("a text starts with its profile");
    return reloco::unexpected(in.error());
  }
  const detail::text_profile wanted = detail::read_profile(in);
  if (!in.ok()) {
    return reloco::unexpected(in.error());
  }
  reloco::result<module> m = module::try_create(alloc, wanted.base, wanted.extra, most);
  if (!m) {
    in.fail_here("the profile cannot be used");
    return reloco::unexpected(in.error());
  }
  const auto done = detail::read_module(in, m.value(), alloc);
  if (!done) {
    return reloco::unexpected(done.error());
  }
  return std::move(m).value();
}

MICROJIT_API reloco::expected<void, text_error> parse_into(module &m, reloco::string_view text) noexcept {
  const reloco::allocator_ref alloc = m.allocator();
  detail::text_reader in(text, alloc);
  const detail::text_site at = in.here();
  if (in.skip_word("profile")) {
    const detail::text_profile wanted = detail::read_profile(in);
    if (!m.groups().contains(wanted.base.required | wanted.extra)) {
      in.fail(at, "the profile asks for more than the module has");
    }
  }
  if (!in.ok()) {
    return reloco::unexpected(in.error());
  }
  return detail::read_module(in, m, alloc);
}
