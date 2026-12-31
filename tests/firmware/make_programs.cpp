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
  out << "constexpr reloco::array<program, " << programs << "> programs{{\n";
  for (std::uint32_t seed = first; seed < first + programs; ++seed) {
    out << "{" << seed << ", R\"ir(" << microjit_test::random_program(seed).make() << ")ir\"},\n";
  }
  out << "}};\n";
  return out ? 0 : 1;
}
