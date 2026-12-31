// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file program_runner.hpp
 * @brief Runs the programs of `random_program.hpp` on the interpreter: their externals, inputs and results.
 */

#include "random_program.hpp"

#include <microjit/ir/interpreter.hpp>
#include <microjit/ir/module.hpp>

#include <reloco/default_allocator.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/span.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ostream>
#include <random>
#include <sstream>
#include <vector>

namespace microjit_test {

struct two_words {
  std::uint64_t first;
  std::uint64_t second;
};

inline std::uint64_t mix(std::uint32_t a, std::uint64_t b) { return (b ^ a) * 0x9E3779B97F4A7C15U + (b >> 29U); }
inline two_words many(std::uint64_t a, std::uint32_t b, std::uint16_t c, std::uint8_t d, bool e, std::uint64_t f,
                      std::uint64_t g, std::uint32_t h, std::uint64_t i) {
  const std::uint64_t all = mix(b, a) + mix(c, f) * 3U + mix(d, g) * 5U + mix(h, i) * 7U + (e ? 1U : 0U);
  return {all, all >> 7U}; // the generated code has to ignore the upper half of the second
}
inline bool touch(unsigned char *memory, std::uint32_t n) {
  RELOCO_UNSAFE("the programs pass the memory of the test") {
    memory[n % 256U] = static_cast<unsigned char>(memory[n % 256U] + n + 1U);
    return memory[n % 256U] % 2U == 1U;
  }
}
/// Reads all of `@ctx`, and leaves in `@m` what it saw.
inline std::uint64_t look(unsigned char *memory) {
  std::uint64_t all = 0;
  RELOCO_UNSAFE("the programs pass the memory of the test") {
    for (std::size_t i = 256; i < 320; ++i) {
      all = mix(memory[i], all);
    }
    memory[all % 256U] = static_cast<unsigned char>(all >> 8U);
  }
  return all;
}

template <class T> std::uintptr_t address(T *p) {
  RELOCO_UNSAFE("only the number is used") { return reinterpret_cast<std::uintptr_t>(p); }
}

using memory = std::vector<unsigned char>; // `memory_size` of them

struct state {
  std::vector<std::uint64_t> results;
  memory bytes;
  bool operator==(const state &o) const { return results == o.results && bytes == o.bytes; }
  friend std::ostream &operator<<(std::ostream &out RELOCO_LIFETIMEBOUND, const state &s) {
    for (const std::uint64_t r : s.results) {
      out << std::hex << r << ' ';
    }
    for (std::size_t i = 0; i < s.bytes.size(); ++i) {
      out << (i % 32U == 0U ? "\n" : " ") << std::hex << unsigned{s.bytes.at(i)};
    }
    return out;
  }
};

/// Different arguments and memory for each run.
class random_inputs {
public:
  explicit random_inputs(std::uint32_t seed) : random_(seed) {}
  void next() {
    numbers_.clear();
    for (int k = 0; k < 7; ++k) {
      const std::uint64_t any = random_();
      const std::uint64_t kind = random_() % 4U;
      numbers_.push_back(kind == 0U ? any % 3U : kind == 1U ? ~(any % 3U) : any);
    }
    bytes_.clear();
    for (std::size_t i = 0; i < memory_size; ++i) {
      bytes_.push_back(static_cast<unsigned char>(random_()));
    }
  }
  [[nodiscard]] std::vector<std::uint64_t> numbers() const { return numbers_; }
  [[nodiscard]] memory bytes() const { return bytes_; }

private:
  std::mt19937_64 random_;
  std::vector<std::uint64_t> numbers_;
  memory bytes_;
};

/// What `f` of @p m does.
inline state interpreted(const microjit::ir::module &m, const std::vector<std::uint64_t> &a, const memory &start) {
  namespace ir = microjit::ir;
  memory bytes = start;
  std::vector<std::uint64_t> results(2);
  const std::vector<std::uint64_t> arguments{address(bytes.data()), a.at(0), a.at(1), a.at(2), a.at(3), a.at(4),
                                             a.at(5) % 2U,          a.at(6)};
  {
    auto engine = [&](ir::symbol callee, reloco::span<const std::uint64_t> given, reloco::span<std::uint64_t> gives) {
      if (callee == m.find("mix").value()) {
        gives[0] = mix(static_cast<std::uint32_t>(given[0]), given[1]);
      } else if (callee == m.find("many").value()) {
        const two_words r = many(given[0], static_cast<std::uint32_t>(given[1]), static_cast<std::uint16_t>(given[2]),
                                 static_cast<std::uint8_t>(given[3]), given[4] != 0U, given[5], given[6],
                                 static_cast<std::uint32_t>(given[7]), given[8]);
        gives[0] = r.first;
        gives[1] = r.second;
      } else if (callee == m.find("look").value()) {
        gives[0] = look(bytes.data());
      } else {
        gives[0] = touch(bytes.data(), static_cast<std::uint32_t>(given[1])) ? 1U : 0U;
      }
    };
    ir::interpreter run(m, engine, reloco::default_allocator());
    const auto end = run.try_call(m.find("f").value(), arguments, results, 10000000);
    EXPECT_TRUE(end.has_value());
    EXPECT_EQ(end.value(), ir::outcome::returned);
  }
  return state{results, bytes};
}

struct seeds {
  std::uint32_t first = 1;
  std::uint32_t count = 0;
};

/// @p usual of them, or what the environment says: MICROJIT_TEST_SEEDS=first,count.
inline seeds seeds_to_test(std::uint32_t usual) {
  seeds chosen{1, usual};
  RELOCO_UNSAFE("nothing changes the environment meanwhile") {
    const char *const wanted = std::getenv("MICROJIT_TEST_SEEDS");
    std::istringstream numbers(wanted == nullptr ? "" : wanted);
    char comma = 0;
    if (wanted != nullptr) {
      numbers >> chosen.first >> comma >> chosen.count;
    }
  }
  return chosen;
}

} // namespace microjit_test
