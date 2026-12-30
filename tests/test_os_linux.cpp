// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <microjit/os/linux.hpp>

#include <reloco/lifetime.hpp>
#include <reloco/value_ref.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

using traits = microjit::os::os_backend_traits<microjit::os::linux_backend_tag>;
using microjit::os::code_range;

/// Machine code of a function that returns @p n, for the CPU of this test.
std::vector<std::uint8_t> returns(std::uint8_t n) {
#if defined(__x86_64__) || defined(__i386__)
  return {0xB8, n, 0, 0, 0, 0xC3}; // mov eax, n; ret
#else
  std::vector<std::uint8_t> bytes;
#if defined(__aarch64__)
  const std::vector<std::uint32_t> words{0x52800000U | std::uint32_t{n} << 5U, 0xD65F03C0U}; // mov w0, #n; ret
#elif defined(__arm__)
  const std::vector<std::uint32_t> words{0xE3A00000U | n, 0xE12FFF1EU}; // mov r0, #n; bx lr
#else
  const std::vector<std::uint32_t> words{0x00000513U | std::uint32_t{n} << 20U, 0x00008067U}; // li a0, n; ret
#endif
  for (const std::uint32_t word : words) {
    for (unsigned shift = 0; shift < 32U; shift += 8U) {
      bytes.push_back(static_cast<std::uint8_t>(word >> shift));
    }
  }
  return bytes;
#endif
}

/// The permissions of the mapping at @p at, such as "r-xs"; empty if there is none.
std::string permissions(std::uintptr_t at) {
  std::ifstream maps("/proc/self/maps");
  maps >> std::hex;
  std::uintptr_t begin = 0;
  std::uintptr_t end = 0;
  char dash = 0;
  std::string allowed;
  std::string rest;
  while (maps >> begin >> dash >> end >> allowed && std::getline(maps, rest)) {
    if (begin <= at && at < end) {
      return allowed;
    }
  }
  return "";
}

class RELOCO_OWNER OsLinux : public ::testing::Test {
protected:
  traits::context_type context = traits::try_create_context().value();

  [[nodiscard]] reloco::value_ref<const traits::context_type> ctx() const RELOCO_LIFETIMEBOUND {
    return reloco::value_ref<const traits::context_type>(context);
  }

  /// The three operations that trust their caller. The tests own the ranges, and nothing runs in what they release.
  [[nodiscard]] std::uintptr_t open(code_range range) const {
    RELOCO_UNSAFE("whole pages of the test") {
      const auto view = traits::try_open_code(ctx(), range);
      EXPECT_TRUE(view.has_value());
      return view ? view.value() : 0U;
    }
  }
  void close(code_range range, std::uintptr_t view) const {
    RELOCO_UNSAFE("what `open` returned") { traits::close_code(ctx(), range, view); }
  }
  void release(code_range range) const {
    RELOCO_UNSAFE("a whole range of the test") { traits::release_code(ctx(), range); }
  }

  /// Writes a function to the start of @p range, and says what view it was written through.
  void write(code_range range, std::uint8_t n) const {
    const std::vector<std::uint8_t> code = returns(n);
    const std::uintptr_t view = open(range);
    ASSERT_NE(view, 0U);
    EXPECT_NE(view, range.base);
    EXPECT_EQ(permissions(view), "rw-s");
    EXPECT_EQ(permissions(range.base), "r-xs");
    RELOCO_UNSAFE("the view is open and larger than the code") {
      std::memcpy(reinterpret_cast<void *>(view), code.data(), code.size());
    }
    close(range, view);
    ASSERT_TRUE(traits::try_synchronize_code(ctx(), range).has_value());
  }

  static int run(std::uintptr_t at) {
    RELOCO_UNSAFE("a function without parameters was written there") { return reinterpret_cast<int (*)()>(at)(); }
  }
};

TEST_F(OsLinux, WritesAndRunsCode) {
  for (const std::uint8_t n : {std::uint8_t{42}, std::uint8_t{7}, std::uint8_t{99}}) {
    const auto range = traits::try_allocate_code(ctx(), 1);
    ASSERT_TRUE(range.has_value());
    write(range.value(), n);
    EXPECT_EQ(run(range.value().base), n);
    release(range.value());
  }
}

TEST_F(OsLinux, ChangesCodeThatHasRun) {
#if defined(MICROJIT_TEST_EMULATED) && !defined(__aarch64__)
  GTEST_SKIP() << "QEMU's user mode does not notice changes through a second mapping";
#endif
  const auto range = traits::try_allocate_code(ctx(), 1);
  ASSERT_TRUE(range.has_value());
  EXPECT_EQ(range.value().size, traits::page_size(ctx()));
  for (const std::uint8_t n : {std::uint8_t{42}, std::uint8_t{7}, std::uint8_t{99}}) {
    write(range.value(), n);
    EXPECT_EQ(run(range.value().base), n);
  }
  release(range.value());
}

// Opening one page leaves the others as they are, and they can run meanwhile.
TEST_F(OsLinux, OpensAPartOfARange) {
  const std::size_t page = traits::page_size(ctx());
  const auto range = traits::try_allocate_code(ctx(), 3U * page);
  ASSERT_TRUE(range.has_value());
  const code_range first{range.value().base, page};
  const code_range last{range.value().base + 2U * page, page};
  write(first, 1);
  write(last, 3);
  const std::uintptr_t view = open(last);
  ASSERT_NE(view, 0U);
  EXPECT_EQ(run(first.base), 1);
  EXPECT_EQ(run(last.base), 3);
  close(last, view);
  release(range.value());
}

TEST_F(OsLinux, RefusesSizesItCannotMap) {
  EXPECT_FALSE(traits::try_allocate_code(ctx(), 0).has_value());
  EXPECT_FALSE(traits::try_allocate_code(ctx(), SIZE_MAX).has_value());
  EXPECT_FALSE(traits::try_allocate_code(ctx(), SIZE_MAX - 2U * traits::page_size(ctx())).has_value());
}

} // namespace
