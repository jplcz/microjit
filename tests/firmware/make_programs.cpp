// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// Writes random programs as an array of C++, for firmware.cpp: make_programs file first count

#include "../random_program.hpp"

#include <reloco/lifetime.hpp>

#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

/// A function for every operation, in the order of the enumerations in `eval.hpp`. It takes and returns 64 bits, and
/// whatever flag there is.
std::string edges() {
  const std::vector<std::string> binary{"add",  "sub",  "mul",  "umulh", "smulh", "udiv", "sdiv",
                                        "urem", "srem", "and",  "or",    "xor",   "shl",  "lshr",
                                        "ashr", "rotl", "rotr", "umin",  "umax",  "smin", "smax"};
  const std::vector<std::string> unary{"neg", "not", "clz", "ctz", "popcnt", "bswap"};
  const std::vector<std::string> flags{"sadd_overflow", "ssub_overflow", "smul_overflow", "umul_overflow"};
  const std::vector<std::string> conditions{"eq", "ne", "ult", "ule", "ugt", "uge", "slt", "sle", "sgt", "sge"};
  std::string text = "profile kernel.1\n";
  for (const std::string &bits :
       {std::string("1"), std::string("8"), std::string("16"), std::string("32"), std::string("64")}) {
    const bool is_long = bits == "64";
    const auto function = [&](const std::string &name, const std::string &body, const std::string &flag) {
      const std::string before =
          is_long ? std::string("(%a: i64, %b: i64, %c: i1)") : std::string("(%a0: i64, %b0: i64, %c: i1)");
      const std::string narrow = is_long ? std::string() : "%a = trunc.i" + bits + " %a0 %b = trunc.i" + bits + " %b0 ";
      const std::string widen = is_long ? std::string("%w = add.i64 %r, 0 ") : std::string("%w = zext.i64 %r ");
      return "func host @" + name + "_" + bits + before + " -> (i64, i64) { ^e: " + narrow + body + widen + flag +
             " }\n";
    };
    const std::string none = "ret %w, 0";
    const std::string one = "%g = zext.i64 %f ret %w, %g";
    for (const std::string &op : binary) {
      text += function(op, "%r = " + op + ".i" + bits + " %a, %b ", none);
    }
    for (const std::string &op : unary) {
      if (op != "bswap" || bits.size() > 1U) {
        text += function(op, "%r = " + op + ".i" + bits + " %a ", none);
      }
    }
    for (const std::string &op : flags) {
      text += function(op, "%r, %f = " + op + ".i" + bits + " %a, %b ", one);
    }
    text += function("add_carry", "%r, %f = add_carry.i" + bits + " %a, %b, %c ", one);
    text += function("sub_borrow", "%r, %f = sub_borrow.i" + bits + " %a, %b, %c ", one);
    for (const std::string &op : conditions) {
      text += function(op, "%f = icmp." + op + ".i" + bits + " %a, %b %r = select.i" + bits + " %f, %a, %b ", one);
    }
  }
  return text;
}

constexpr int calls_in_long_function = 500;
/// A loop around more code than the short branches of RISC-V reach.
std::string long_function() {
  std::string text =
      "profile kernel.1\nexternal @mix(i32, i64) -> i64\nfunc host @f(%first: i64, %rounds: i32) -> i64 {\n"
      "^e:\nbr ^loop(%first, %rounds)\n^loop(%x0: i64, %left: i32):\n";
  for (int i = 0; i < calls_in_long_function; ++i) {
    text += "%x" + std::to_string(i + 1) + " = call @mix(" + std::to_string(i) + ", %x" + std::to_string(i) + ")\n";
  }
  const std::string last = "%x" + std::to_string(calls_in_long_function);
  return text + "%next = sub.i32 %left, 1\n%more = icmp.ne.i32 %next, 0\nbr_if %more, ^loop(" + last +
         ", %next), ^done\n^done:\nret " + last + "\n}\n";
}

/// In parts, as compilers need not take such long literals.
void write_literal(std::ostream &out, const std::string &name, const std::string &text) {
  out << "constexpr const char *" << name << " =\n";
  std::istringstream lines(text);
  for (std::string line; std::getline(lines, line);) {
    out << "\"" << line << "\\n\"\n";
  }
  out << ";\n";
}

int main(int count, char **given) {
  std::vector<std::string> arguments;
  RELOCO_UNSAFE("`main` gets that many strings") {
    for (int i = 0; i < count; ++i) {
      arguments.emplace_back(given[i]);
    }
  }
  if (arguments.size() != 4U) {
    return 1;
  }
  std::ofstream out(arguments.at(1));
  std::uint32_t first = 0;
  std::uint32_t programs = 0;
  std::istringstream(arguments.at(2)) >> first;
  std::istringstream(arguments.at(3)) >> programs;
  write_literal(out, "edges", edges());
  write_literal(out, "long_function", long_function());
  out << "constexpr std::uint32_t calls_in_long_function = " << calls_in_long_function << ";\n";
  out << "constexpr reloco::array<program, " << programs << "> programs{{\n";
  for (std::uint32_t seed = first; seed < first + programs; ++seed) {
    out << "{" << seed << ", R\"ir(" << microjit_test::random_program(seed).make() << ")ir\"},\n";
  }
  out << "}};\n";
  return out ? 0 : 1;
}
