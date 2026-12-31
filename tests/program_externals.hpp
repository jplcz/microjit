// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file program_externals.hpp
 * @brief The functions that the programs of `random_program.hpp` call. They need no library, so firmware has them too.
 */

#include <reloco/lifetime.hpp>

#include <cstddef>
#include <cstdint>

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
/// Reads the first 64 bytes, and all of `@ctx`.
inline std::uint64_t peek(const unsigned char *memory) {
  std::uint64_t all = 1;
  RELOCO_UNSAFE("the programs pass the memory of the test") {
    for (std::size_t i = 0; i < 64; ++i) {
      all = mix(memory[i], all);
      all = mix(memory[i + 256U], all);
    }
  }
  return all;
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

} // namespace microjit_test
