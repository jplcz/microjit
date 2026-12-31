// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file random_program.hpp
 * @brief Random programs in the text format, to compare code generators with the interpreter.
 *
 * Each has a host function `@f(ptr, i64, i64, i32, i16, i8, i1, i64) -> (i64, i64)`, whose pointer is to
 * `memory_size` bytes, and which always returns. The first 256 bytes are the region `@m`, 64 are `@ctx`, and the last
 * 32 are `@rom`. It calls internal functions, and the externals `@mix(i32, i64) -> i64`,
 * `@many(i64, i32, i16, i8, i1, i64, i64, i32, i64) -> (i64, i32)`, `@touch(ptr, i32) -> i1` and `@look(ptr) -> i64`.
 * `program_runner.hpp` has these.
 */

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace microjit_test {

inline constexpr std::size_t memory_size = 352;

class random_program {
public:
  /// With @p long_atomics, there are atomic accesses of i64, too, which only targets with 64 bits have.
  explicit random_program(std::uint32_t seed, bool long_atomics = false) : random_(seed), long_atomics_(long_atomics) {}

  std::string make() {
    atomics_ = one_in(2);
    text_ = std::string("profile kernel.1") + (long_atomics_ ? " + atomic_long" : "") +
            "\nregion @m\nregion @ctx private\nregion @rom readonly\nregion @s\n"
            "external @mix(i32, i64) -> i64 pure\n"
            "external @many(i64, i32, i16, i8, i1, i64, i64, i32, i64) -> (i64, i32) pure\n"
            "external @touch(ptr, i32) -> i1 reads(@m) writes(@m)\n"
            "external @look(ptr) -> i64 reads(@ctx) writes(@m)\n";
    const std::string rest = ", %b: i64, %c: i64, %d: i32, %e: i16, %g: i8, %h: i1, %i: i64";
    // Later functions are called by earlier ones, so nothing recurses.
    functions_ = 1U + below(3);
    for (unsigned n = 0; n < functions_; ++n) {
      const bool host = n == 0U;
      text_ += host ? "func host @f(%p: ptr" + rest + ") -> (i64, i64) {\n"
                    : "func @g" + std::to_string(n) + "(%p: ptr" + rest + ") -> (i64, i64) {\n";
      function(n);
    }
    for (unsigned n = 1; n < functions_; ++n) {
      text_ += "link @l" + std::to_string(n) + " = @g" + std::to_string(n) + "\n";
    }
    return text_;
  }

private:
  struct named {
    std::string name;
    std::string type;
    std::string made_by; ///< What gave it, if that was one value.
  };
  using pool = std::vector<named>;

  std::uint32_t below(std::uint32_t n) { return static_cast<std::uint32_t>(random_() % n); }
  bool one_in(std::uint32_t n) { return below(n) == 0U; }
  template <class T> T any(const std::vector<T> &from) {
    return from.at(below(static_cast<std::uint32_t>(from.size())));
  }
  std::string fresh() { return "%v" + std::to_string(next_++); }
  std::string label(const std::string &stem) { return "^" + stem + std::to_string(next_++); }
  void line(const std::string &pattern) { text_ += "  " + filled(pattern) + "\n"; }
  /// `$i32` stands for some value of that type.
  std::string filled(const std::string &pattern) {
    std::string filled;
    for (std::size_t at = 0; at < pattern.size();) {
      if (pattern.at(at) != '$') {
        filled.push_back(pattern.at(at++));
        continue;
      }
      std::size_t end = at + 2U;
      while (end < pattern.size() && pattern.at(end) >= '0' && pattern.at(end) <= '9') {
        ++end;
      }
      filled += use(pattern.substr(at + 1U, end - at - 1U));
      at = end;
    }
    return filled;
  }

  std::string constant(const std::string &type) {
    const unsigned bits = type == "i1" ? 1U : type == "i8" ? 8U : type == "i16" ? 16U : type == "i32" ? 32U : 64U;
    const std::uint64_t mask = ~std::uint64_t{0} >> (64U - bits);
    const std::uint64_t small = below(200);
    const std::uint64_t upper = random_();
    const std::uint64_t lower = random_();
    const std::vector<std::uint64_t> some{0,     1,           mask,        mask >> 1U, (mask >> 1U) + 1U,
                                          small, 0x80000000U, 0xFFFFFFFFU, 0x7FFFFFFF, upper << 32U | lower};
    const std::uint64_t chosen = any(some);
    return std::to_string(chosen & mask);
  }
  /// A value of this type, or a constant.
  std::string use(const std::string &type) {
    std::vector<std::string> fitting;
    for (const named &each : values_) {
      if (each.type == type) {
        fitting.push_back(each.name);
      }
    }
    if (fitting.empty() || one_in(6)) {
      return constant(type);
    }
    // Both values that were just made, and old ones, which have to be kept somewhere.
    return one_in(2) ? fitting.at(fitting.size() - 1U) : any(fitting);
  }
  void define(const std::string &type, const std::string &what) {
    const std::string name = fresh();
    const std::string all = filled(what);
    text_ += "  " + name + " = " + all + "\n";
    values_.push_back({name, type, all});
  }
  void define(const std::string &first, const std::string &second, const std::string &what) {
    const std::string a = fresh();
    const std::string b = fresh();
    line(a + ", " + b + " = " + what);
    values_.push_back({a, first, ""});
    values_.push_back({b, second, ""});
  }

  std::string integer_type() {
    const std::uint32_t at = below(static_cast<std::uint32_t>(types_.size()));
    return types_.at(at);
  }
  /// i32 or i64.
  std::string long_type() {
    const std::uint32_t at = 3U + below(2);
    return types_.at(at);
  }
  std::string wider(const std::string &than) {
    const std::size_t at = index(than);
    const std::uint32_t more = below(static_cast<std::uint32_t>(types_.size() - at - 1U));
    return types_.at(at + 1U + more);
  }
  [[nodiscard]] std::size_t index(const std::string &type) const {
    std::size_t i = 0;
    while (types_.at(i) != type) {
      ++i;
    }
    return i;
  }

  /// An address in the memory, with room for 8 bytes, and an offset.
  std::string pointer() {
    const std::string masked = fresh();
    const std::string at = fresh();
    const bool forward = !one_in(3);
    if (forward && one_in(2)) {
      // An index that is shifted, by what fits into an address or by more.
      const std::uint32_t shift = below(5);
      const std::string small = fresh();
      const std::string mask = std::to_string(0xe8U >> shift);
      line(small + " = and.i64 $i64, " + mask);
      line(masked + " = shl.i64 " + small + ", " + std::to_string(shift));
      line(at + " = ptradd %p, " + masked);
    } else if (forward) {
      const std::string index = long_type();
      line(masked + " = and." + index + " $" + index + ", 0xe8");
      line(at + " = ptradd %p, " + masked);
    } else {
      line(masked + " = or.i8 $i8, 0x80"); // -128 to -1, from the middle on
      const std::string middle = fresh();
      line(middle + " = ptradd %p, i32 136");
      line(at + " = ptradd_s " + middle + ", " + masked);
    }
    const int offset = static_cast<int>(below(17)) - (forward ? 0 : 8);
    return at + " + " + std::to_string(offset);
  }
  const std::string arguments = "(%p, $i64, $i64, $i32, $i16, $i8, $i1, $i64)";

  /// A value of this type, with the type in front if it is a constant.
  std::string typed(const std::string &type) {
    const std::string value = use(type);
    return value.at(0) == '%' ? value : type + " " + value;
  }

  /// Something that was done before, exactly. The result may be another one if it uses memory.
  bool repeat() {
    pool made;
    for (const named &each : values_) {
      if (!each.made_by.empty()) {
        made.push_back(each);
      }
    }
    if (made.empty()) {
      return false;
    }
    const named again = any(made);
    define(again.type, again.made_by);
    return true;
  }

  /// Accesses with a fixed distance from the pointer, as to the registers of a guest. Some overlap.
  void fixed_access(const std::string &type) {
    const std::vector<std::string> places{"256", "260", "264", "268", "272", "276", "258", "261"};
    const std::vector<std::string> orders{"", "", "", ", aligned", ", le", ", be", ", volatile"};
    const std::string order = any(orders);
    const std::string place = any(places);
    const std::string suffix = order == ", aligned" && (place == "258" || place == "261") ? "" : order;
    if (one_in(8)) {
      return define(type, "load." + type + " @rom, %p + 3" + (one_in(2) ? "20" : "28"));
    }
    if (one_in(2)) {
      return define(type, "load." + type + " @ctx, %p + " + place + (type == "i64" ? "" : suffix));
    }
    line("store." + type + " @ctx, $" + type + ", %p + " + place + (type == "i64" ? "" : suffix));
  }

  /// Memory in the frame, and addresses as numbers, of which only what does not depend on the place may be seen.
  void local_access(const std::string &type) {
    const std::vector<std::string> offsets{"0", "4", "8", "13", "30", "32"};
    const std::string offset = any(offsets);
    switch (below(6)) {
    case 0:
      return line("store." + type + " @s, $" + type + ", %local + " + offset);
    case 1:
      return define(type, "load." + type + " @s, %local + " + offset);
    case 2: {
      const std::string index = fresh();
      const std::string at = fresh();
      line(index + " = and.i32 $i32, 31");
      line(at + " = ptradd %local, " + index);
      return one_in(2) ? line("store." + type + " @s, $" + type + ", " + at)
                       : define(type, "load." + type + " @s, " + at);
    }
    case 3: {
      const std::string index = fresh();
      const std::string at = fresh();
      const std::string start = fresh();
      const std::string end = fresh();
      const std::string number = one_in(2) ? long_type() : type;
      const std::string base = one_in(2) ? std::string("%local") : std::string("%p");
      line(index + " = and.i32 $i32, 127");
      line(at + " = ptradd " + base + ", " + index);
      line(start + " = ptrtoint." + number + " " + base);
      line(end + " = ptrtoint." + number + " " + at);
      if (number == "i64") { // the upper half may differ where an address has 32 bits
        const std::string whole = fresh();
        line(whole + " = sub.i64 " + end + ", " + start);
        return define(number, "and.i64 " + whole + ", 0xFFFFFFFF");
      }
      return define(number, "sub." + number + " " + end + ", " + start);
    }
    case 4: {
      const std::string number = fresh();
      line(number + " = ptrtoint." + type + " %local");
      return define(type, "and." + type + " " + number + ", 7");
    }
    default:
      return one_in(2) ? line("store.i8 @s, $i8, %odd + 2") : define("i8", "load.i8 @s, %odd + 2");
    }
  }

  /// Atomic accesses, of which each is alone here, so that they have one possible result.
  void atomic_access(bool may_enter_slow) {
    const std::vector<std::string> sizes{"i8", "i16", "i32", "i64"};
    const std::uint32_t size = below(long_atomics_ ? 4 : 3);
    const std::string type = sizes.at(size);
    const std::string multiple = std::to_string(below(17U >> size) << size);
    std::string at;
    if (one_in(12)) {
      at = "@ctx, %p + 264";                  // it is private, but this is allowed
    } else if (may_enter_slow && one_in(3)) { // others do not see it
      at = "@s, %local + " + multiple;
    } else {
      const std::string index = fresh();
      const std::string pointer = fresh();
      line(index + " = and.i32 $i32, 0xe8");
      line(pointer + " = ptradd %p, " + index);
      at = "@m, " + pointer + " + " + multiple;
    }
    const std::vector<std::string> orders{"relaxed", "acquire", "release", "acq_rel", "seq_cst"};
    const std::vector<std::string> changes{"add", "and", "or", "xor", "xchg", "umin", "umax", "smin", "smax"};
    const std::size_t order = below(3);
    const std::string some = any(orders);
    std::string slow;
    if (may_enter_slow && one_in(4)) {
      slow = ", when $i1, else ";
    }
    const std::string gives = slow.empty() ? "" : slow + "^slow_" + type + "($i64, $i32)";
    switch (below(6)) {
    case 0:
      return define(type, "atomic_load." + type + " " + at + ", " + orders.at(order == 2U ? 4U : order) + gives);
    case 1:
      return line("atomic_store." + type + " " + at.substr(0, at.find(' ')) + " $" + type +
                  at.substr(at.find(' ') - 1U) + ", " + orders.at(order * 2U) +
                  (slow.empty() ? "" : slow + "^slow_store($i8)"));
    case 2: {
      const std::size_t which = 1U + below(4);
      return line("fence " + orders.at(which));
    }
    case 3: {
      const std::string expected = fresh();
      line(expected + " = " +
           (one_in(4) ? "atomic_load." + type + " " + at + ", relaxed" : "or." + type + " $" + type + ", 0"));
      return define(type, "i1",
                    "atomic_cmpxchg." + type + " " + at.substr(0, at.find(' ')) + " " + expected + ", $" + type +
                        at.substr(at.find(' ') - 1U) + ", " + some +
                        (slow.empty() || type != "i32" ? "" : slow + "^slow_exchange($i64)"));
    }
    default: {
      const std::string change = any(changes);
      return define(type, "atomic_rmw." + change + "." + type + " " + at.substr(0, at.find(' ')) + " $" + type +
                              at.substr(at.find(' ') - 1U) + ", " + some + gives);
    }
    }
  }

  void operation(unsigned function, bool may_enter_slow) {
    if (atomics_ && one_in(8)) {
      return atomic_access(may_enter_slow);
    }
    if (may_enter_slow && one_in(9)) {
      const std::string type = integer_type();
      return local_access(type == "i1" ? "i16" : type);
    }
    if (one_in(6) && repeat()) {
      return;
    }
    if (one_in(5)) {
      const std::string type = integer_type();
      return fixed_access(type == "i1" ? "i32" : type);
    }
    const std::vector<std::string> binary{"add",  "sub",  "mul",  "umulh", "smulh", "udiv", "sdiv",
                                          "urem", "srem", "and",  "or",    "xor",   "shl",  "lshr",
                                          "ashr", "rotl", "rotr", "umin",  "umax",  "smin", "smax"};
    const std::vector<std::string> one{"neg", "not", "clz", "ctz", "popcnt"};
    const std::vector<std::string> conditions{"eq", "ne", "ult", "ule", "ugt", "uge", "slt", "sle", "sgt", "sge"};
    const std::vector<std::string> overflows{"sadd_overflow", "ssub_overflow", "smul_overflow", "umul_overflow"};
    const std::string t = integer_type();
    const std::string memory = t == "i1" ? "i32" : t;
    const std::string some = "$" + t;
    const std::string stored = "$" + memory;
    const std::string condition = any(conditions);
    const bool first = one_in(2);
    const std::uint32_t kind = below(may_enter_slow ? 20U : 17U);
    if (kind == 9U || kind == 10U || kind == 17U || kind == 18U) {
      return access(kind, memory);
    }
    switch (kind) {
    case 0: {
      const std::string op = any(one);
      return define(t, op + "." + t + " " + some);
    }
    case 1:
      return define("i1", "icmp." + condition + "." + t + " " + some + ", " + some);
    case 2: {
      const std::string op = any(overflows);
      return define(t, "i1", op + "." + t + " " + some + ", " + some);
    }
    case 3:
      return define(t, "i1", (first ? "add_carry." : "sub_borrow.") + t + " " + some + ", " + some + ", $i1");
    case 4: {
      const std::string name = fresh();
      line(name + " = icmp." + condition + ".i32 $i32, $i32");
      return define(t, "select." + t + " " + name + ", " + some + ", " + some);
    }
    case 5:
      return define(t, "select." + t + " $i1, " + some + ", " + some);
    case 6:
    case 7: {
      const std::string from = t == "i64" ? "i8" : t;
      const std::string to = wider(from);
      const std::string value = typed(from);
      return define(to, (first ? "zext." : "sext.") + to + " " + value);
    }
    case 8: {
      const std::string to = t == "i64" ? "i8" : t;
      const std::string from = wider(to);
      const std::string value = typed(from);
      return define(to, "trunc." + to + " " + value);
    }
    case 11: {
      const std::string swapped = t == "i1" || t == "i8" ? "i64" : t;
      return define(swapped, "bswap." + swapped + " $" + swapped);
    }
    case 12:
      return external();
    case 13: {
      std::vector<std::string> later;
      for (unsigned n = functions_ - 1U; n > function; --n) {
        later.push_back((one_in(3) ? std::string("@l") : std::string("@g")) + std::to_string(n));
      }
      if (later.empty()) {
        return external();
      }
      const std::string callee = any(later);
      return define("i64", "i64", "call " + callee + arguments);
    }
    case 14:
      return operate_on_memory(memory, may_enter_slow);
    case 15: {
      const std::string shifted = fresh();
      const std::string type = one_in(4) ? memory : long_type();
      const std::string amount = std::to_string(below(5));
      line(shifted + " = shl." + type + " $" + type + ", " + amount);
      const std::string other = use(type);
      return define(type, "add." + type + " " + (first ? shifted + ", " + other : other + ", " + shifted));
    }
    case 19:
      return define(memory, "detour." + memory + " $i1, " + stored + ", ^slow_" + memory + "($i64, $i32)");
    default: {
      const std::string op = any(binary);
      return define(t, op + "." + t + " " + some + ", " + some);
    }
    }
  }

  void access(std::uint32_t kind, const std::string &memory) {
    const std::vector<std::string> orders{"", ", le", ", be", ", be, volatile"};
    const std::string order = any(orders);
    const std::string where = " @m, " + pointer() + order;
    const std::string stored = " @m, $" + memory + where.substr(3);
    switch (kind) {
    case 9:
      return define(memory, "load." + memory + where);
    case 10:
      return line("store." + memory + stored);
    case 17:
      return define(memory, "load." + memory + where + ", when $i1, else ^slow_" + memory + "($i64, $i32)");
    default:
      return line("store." + memory + stored + ", when $i1, else ^slow_store($i8)");
    }
  }

  /// A load that only the operation after it uses, which can then have an operand in memory, unless that changes.
  void operate_on_memory(const std::string &type, bool may_guard) {
    const std::vector<std::string> some{"add", "sub", "and", "or", "xor", "icmp.eq", "icmp.ult", "icmp.sge"};
    const std::vector<std::string> places{"256", "260", "264", "272"};
    const std::string loaded = fresh();
    const std::string op = any(some);
    const std::string place = any(places);
    if (one_in(2)) {
      line(loaded + " = load." + type + " @ctx, %p + " + place);
    } else {
      const std::string at = pointer();
      line(loaded + " = load." + type + " @m, " + at);
    }
    if (one_in(3)) {
      line("store." + type + " @ctx, $" + type + ", %p + " + place);
    } else if (may_guard && one_in(3)) {
      guard();
    } else if (one_in(4)) {
      external();
    }
    const std::string other = use(type);
    const bool first = one_in(2);
    const std::string what = op + "." + type + " " + (first ? loaded + ", " + other : other + ", " + loaded);
    if (op.size() < 4U) {
      return define(type, what);
    }
    const std::string holds = fresh();
    line(holds + " = " + what);
    if (one_in(3)) {
      line("store." + type + " @ctx, $" + type + ", %p + " + place);
    }
    define(type, "select." + type + " " + holds + ", $" + type + ", $" + type);
  }

  void external() {
    switch (below(4)) {
    case 0:
      return define("i64", "call @mix($i32, $i64)");
    case 1:
      return define("i64", "i32", "call @many($i64, $i32, $i16, $i8, $i1, $i64, $i64, $i32, $i64)");
    case 2:
      return define("i64", "call @look(%p)");
    default:
      return define("i1", "call @touch(%p, $i32)");
    }
  }

  void guard() {
    // Usually true, or little would run after the first ones.
    const std::string likely = fresh();
    const std::string against = constant("i32");
    const bool first = one_in(2);
    line(likely + " = icmp.ne.i32 $i32, " + against);
    line("guard " + likely + ", " + (first ? "^out1($i64, $i64)" : "^out2($i16)"));
  }

  void statements(unsigned function, unsigned depth, unsigned count) {
    for (; count > 0U; --count) {
      const std::uint32_t kind = below(16);
      if (kind == 0U && depth < 3U) {
        either(function, depth);
      } else if (kind == 1U && depth < 3U) {
        loop(function, depth);
      } else if (kind == 2U) {
        guard();
      } else if (kind == 3U && depth < 3U) {
        many_ways(function, depth);
      } else {
        operation(function, true);
      }
    }
  }

  void either(unsigned function, unsigned depth) {
    const std::string then = label("then");
    const std::string otherwise = label("else");
    const std::string after = label("after");
    const bool skips = one_in(3);
    line("br_if $i1, " + then + ", " + (skips ? after + "($i64, $i8)" : otherwise));
    const pool before = values_;
    for (const std::string &each : skips ? std::vector<std::string>{then} : std::vector<std::string>{then, otherwise}) {
      text_ += each + ":\n";
      const std::uint32_t count = below(6);
      statements(function, depth + 1U, count);
      line("br " + after + "($i64, $i8)");
      values_ = before;
    }
    parameters(after, {"i64", "i8"});
  }

  /// Cases that are close together, far apart, or both; some lead to the same block, and some to what follows.
  void many_ways(unsigned function, unsigned depth) {
    const std::string type = integer_type();
    const unsigned bits = type == "i1" ? 1U : type == "i8" ? 8U : type == "i16" ? 16U : type == "i32" ? 32U : 64U;
    const std::uint64_t mask = ~std::uint64_t{0} >> (64U - bits);
    std::set<std::uint64_t> numbers;
    for (std::uint32_t groups = 1U + below(3); groups > 0U; --groups) {
      std::uint64_t number = one_in(2) ? 0U : std::stoull(constant(type));
      for (std::uint32_t count = below(12); count > 0U; --count) {
        numbers.insert(number & mask);
        number += 1U + (one_in(4) ? below(9) : 0U);
      }
    }
    std::string value = "$" + type;
    const std::vector<std::uint64_t> sorted(numbers.begin(), numbers.end());
    if (!sorted.empty() && !one_in(4)) {
      // One of these and what is near it, or it would nearly always be another number.
      const std::string small = fresh();
      const std::string moved = fresh();
      const std::string distance = std::to_string(std::min<std::uint64_t>(mask, 15));
      line(small + " = and." + type + " $" + type + ", " + distance);
      line(moved + " = add." + type + " " + small + ", " + std::to_string(sorted.at(0)));
      value = moved;
    }
    const std::string after = label("after");
    std::vector<std::string> arms;
    for (std::uint32_t count = 1U + below(3); count > 0U; --count) {
      arms.push_back(label("arm"));
    }
    std::set<std::string> used{arms.at(0)}; // from the others, nothing defined before could be used
    std::string cases;
    for (const std::uint64_t number : numbers) {
      const std::string arm = any(arms);
      const bool skips = one_in(3);
      const std::string to = skips ? after + "($i64, $i8)" : arm + "($i64)";
      if (!skips) {
        used.insert(arm);
      }
      cases += (cases.empty() ? "" : ", ") + std::to_string(number) + ": " + to;
    }
    line("switch." + type + " " + value + ", [" + cases + "], " + arms.at(0) + "($i64)");
    const pool before = values_;
    for (const std::string &arm : used) {
      parameters(arm, {"i64"});
      const std::uint32_t count = below(5);
      statements(function, depth + 1U, count);
      line("br " + after + "($i64, $i8)");
      values_ = before;
    }
    parameters(after, {"i64", "i8"});
  }

  /// The values go around in circles, which makes the moves at the end difficult.
  void loop(unsigned function, unsigned depth) {
    const std::string head = label("loop");
    const std::string done = label("done");
    const std::vector<std::string> kinds{"i64", "i64", "i32", "i32", "i16"};
    const std::uint32_t rounds = 1U + below(4);
    std::string start = "(" + std::to_string(rounds);
    for (const std::string &kind : kinds) {
      start += ", $" + kind;
    }
    line("br " + head + start + ")");
    std::vector<std::string> all{"i32"};
    for (const std::string &kind : kinds) {
      all.push_back(kind);
    }
    // Nothing else may use the counter: it is not among the values.
    pool known = values_;
    values_.clear();
    parameters(head, all);
    const pool inside = values_;
    for (std::size_t i = 1; i < inside.size(); ++i) {
      known.push_back(inside.at(i));
    }
    values_ = known;
    const std::uint32_t count = 1U + below(8);
    statements(function, depth + 1U, count);
    const std::string left = fresh();
    const std::string more = fresh();
    line(left + " = sub.i32 " + inside.at(0).name + ", 1");
    line(more + " = icmp.ne.i32 " + left + ", 0");
    std::string again = "(" + left;
    for (const std::size_t other : {std::size_t{2}, std::size_t{1}, std::size_t{4}, std::size_t{3}}) {
      const bool turns = one_in(2);
      again += ", " + (turns ? inside.at(other).name : "$" + inside.at(other).type);
    }
    again += ", $i16)";
    line("br_if " + more + ", " + head + again + ", " + done);
    text_ += done + ":\n";
  }

  void parameters(const std::string &block, const std::vector<std::string> &types) {
    std::string list;
    for (const std::string &type : types) {
      const std::string name = fresh();
      list += (list.empty() ? "" : ", ") + name + ": " + type;
      values_.push_back({name, type, ""});
    }
    text_ += block + "(" + list + "):\n";
  }

  void function(unsigned index) {
    const pool own{{"%b", "i64", ""}, {"%c", "i64", ""}, {"%d", "i32", ""}, {"%e", "i16", ""},
                   {"%g", "i8", ""},  {"%h", "i1", ""},  {"%i", "i64", ""}};
    values_ = own;
    text_ += "^entry:\n";
    line("%odd = stack_slot 3, align 1");
    line("%local = stack_slot 40, align 8");
    const std::vector<std::string> offsets{"0", "8", "16", "24", "32"};
    for (const std::string &offset : offsets) {
      line("store.i64 @s, $i64, %local + " + offset);
    }
    line("store.i8 @s, $i8, %odd + 2");
    const std::uint32_t count = 5U + below(40);
    statements(index, 0, count);
    // Everything that is still alive counts, so that some of it has to be in memory.
    std::string sum = "$i64";
    const pool alive = values_;
    for (const named &each : alive) {
      if (each.type == "i64" && !one_in(3)) {
        const std::string next = fresh();
        line(next + " = xor.i64 " + sum + ", " + each.name);
        sum = next;
      }
    }
    if (index > 0U && functions_ - index > 1U && one_in(3)) {
      line((one_in(2) ? std::string("tail_call @l") : std::string("tail_call @g")) + std::to_string(index + 1U) +
           arguments);
    } else {
      line("ret " + sum + ", $i64");
    }
    const std::vector<std::string> types = types_;
    for (const std::string &type : types) {
      if (type != "i1") {
        values_ = own;
        text_ += "slow ";
        parameters_with_result("^slow_" + type, {"i64", "i32"}, type);
        rare(index);
        line("resume $" + type);
      }
    }
    values_ = own;
    text_ += "slow ";
    parameters_with_result("^slow_exchange", {"i64"}, "(i32, i1)");
    rare(index);
    line("resume $i32, $i1");
    values_ = own;
    text_ += "slow ";
    parameters("^slow_store", {"i8"});
    rare(index);
    line("resume");
    values_ = own;
    text_ += "exit ";
    parameters("^out1", {"i64", "i64"});
    rare(index, false);
    line("ret $i64, $i64");
    values_ = own;
    text_ += "exit ";
    parameters("^out2", {"i16"});
    line("ret $i64, $i64");
    text_ += "}\n";
  }

  void parameters_with_result(const std::string &block, const std::vector<std::string> &types,
                              const std::string &gives) {
    parameters(block, types);
    text_.erase(text_.size() - 2U);
    text_ += " -> " + gives + ":\n";
  }

  void rare(unsigned function, bool guards = true) {
    for (unsigned n = below(8); n > 0U; --n) {
      if (guards && one_in(5)) {
        guard();
      } else {
        operation(function, false);
      }
    }
  }

  std::mt19937 random_;
  std::string text_;
  pool values_;
  unsigned next_ = 0;
  unsigned functions_ = 0;
  bool long_atomics_;
  bool atomics_ = false; ///< Not all have them, because they are in the way of what optimizers do.
  const std::vector<std::string> types_{"i1", "i8", "i16", "i32", "i64"};
};

} // namespace microjit_test
