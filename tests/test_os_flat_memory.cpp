// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include <microjit/os/flat_memory.hpp>

#include <reloco/error.hpp>
#include <reloco/lifetime.hpp>
#include <reloco/scope.hpp>
#include <reloco/value_ref.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace {

using microjit::os::code_range;
using traits = microjit::os::os_backend_traits<microjit::os::flat_memory_tag<64, 100>>;
using context_type = traits::context_type;

class OsFlatMemory : public ::testing::Test {};

void release(const context_type &context, code_range range) {
  RELOCO_UNSAFE("a range of the test, in memory that nothing uses") {
    traits::release_code(reloco::value_ref<const context_type>(context), range);
  }
}
reloco::result<code_range> allocate(const context_type &context, std::size_t size) {
  return traits::try_allocate_code(reloco::value_ref<const context_type>(context), size);
}

// Nothing is ever read or written here, so any address will do.
TEST_F(OsFlatMemory, UsesTheFirstPagesThatFit) {
  const context_type context(0x20000000U, 640);
  EXPECT_EQ(context.capacity(), 640U);
  const code_range a = allocate(context, 1).value();
  const code_range b = allocate(context, 129).value();
  const code_range c = allocate(context, 64).value();
  EXPECT_EQ(a.base, 0x20000000U);
  EXPECT_EQ(a.size, 64U);
  EXPECT_EQ(b.base, 0x20000040U);
  EXPECT_EQ(b.size, 192U);
  EXPECT_EQ(c.base, 0x20000100U);
  EXPECT_EQ(context.available(), 320U);

  release(context, b);
  EXPECT_EQ(allocate(context, 256).value().base, 0x20000140U); // the gap is too small
  EXPECT_EQ(allocate(context, 192).value().base, b.base);
  EXPECT_EQ(allocate(context, 65).error(), reloco::error::allocation_failed);
  EXPECT_EQ(context.available(), 64U); // what a failed attempt had taken is free again
  EXPECT_EQ(allocate(context, 64).value().base, 0x20000240U);
  EXPECT_EQ(context.available(), 0U);
}

TEST_F(OsFlatMemory, UsesOnlyWholePages) {
  const context_type context(0x20000001U, 64U * 3U);
  EXPECT_EQ(context.capacity(), 128U);
  EXPECT_EQ(allocate(context, 128).value().base, 0x20000040U);
  EXPECT_EQ(context_type(0x20000001U, 126).capacity(), 0U);
  EXPECT_EQ(context_type(0x20000001U, 10).capacity(), 0U);
  EXPECT_EQ(context_type(0x20000000U, 0).capacity(), 0U);
  EXPECT_EQ(context_type(0x20000000U, 1U << 20U).capacity(), 6400U); // as the tag says
}

TEST_F(OsFlatMemory, RefusesSizesThatDoNotFit) {
  const context_type context(0x20000000U, 640);
  EXPECT_EQ(allocate(context, 0).error(), reloco::error::invalid_argument);
  EXPECT_EQ(allocate(context, 641).error(), reloco::error::allocation_failed);
  EXPECT_EQ(allocate(context, SIZE_MAX).error(), reloco::error::allocation_failed);
  EXPECT_EQ(context.available(), 640U);
  EXPECT_EQ(allocate(context_type(0, 0), 1).error(), reloco::error::allocation_failed);
}

// The same RAM on another bus.
TEST_F(OsFlatMemory, WritesAtTheOtherAddress) {
  const context_type context(0x10000010U, 640, 0x20000010U);
  const code_range range = allocate(context, 64).value();
  EXPECT_EQ(range.base, 0x10000040U);
  RELOCO_UNSAFE("nothing is written") {
    EXPECT_EQ(traits::try_open_code(reloco::value_ref<const context_type>(context), range).value(), 0x20000040U);
  }
}

// What was written is still there.
TEST_F(OsFlatMemory, SynchronizesRealMemory) {
  std::vector<unsigned char> bytes(1000, 0x5A);
  const context_type context(reinterpret_cast<std::uintptr_t>(bytes.data()), bytes.size());
  const code_range range = allocate(context, 700).value();
  EXPECT_TRUE(traits::try_synchronize_code(reloco::value_ref<const context_type>(context), range).has_value());
  EXPECT_EQ(bytes, std::vector<unsigned char>(1000, 0x5A));
}

TEST_F(OsFlatMemory, ThreadsNeverShareAPage) {
  const context_type context(0, 512); // few pages, so that they often want the same ones
  std::vector<std::atomic<int>> users(8);
  std::atomic<int> mistakes{0};
  std::atomic<int> successes{0};
  const auto work = [&](std::size_t seed) {
    for (std::size_t round = 0; round < 50000U; ++round) {
      const auto range = allocate(context, (seed * 7U + round * 13U) % 200U + 1U);
      if (!range) {
        continue;
      }
      ++successes;
      const std::size_t first = range.value().base / 64U;
      const std::size_t count = range.value().size / 64U;
      for (std::size_t i = 0; i < count; ++i) {
        mistakes += users.at(first + i).fetch_add(1) == 0 ? 0 : 1;
      }
      for (std::size_t i = 0; i < count; ++i) {
        users.at(first + i).fetch_sub(1);
      }
      release(context, range.value());
    }
  };
  const auto finished = reloco::scope([&](reloco::thread_scope &threads) {
    std::vector<reloco::scoped_join_handle<void>> running; // each waits for its thread when it is destroyed
    for (std::size_t i = 0; i < 4U; ++i) {
      auto one = threads.spawn([&work, i]() noexcept { work(i); });
      ASSERT_TRUE(one.has_value());
      running.push_back(std::move(one).value());
    }
  });
  EXPECT_TRUE(finished.has_value());
  EXPECT_EQ(mistakes.load(), 0);
  EXPECT_GT(successes.load(), 0);
  EXPECT_EQ(context.available(), 512U);
}

} // namespace
