// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <microjit/os/backend.hpp>
#include <microjit/os/backend_archetype.hpp>

#include <reloco/error.hpp>
#include <reloco/value_ref.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace {

using microjit::os::code_range;

// The smallest port: a microcontroller without an MMU, whose RAM is always writable and executable. One allocation.
struct flat_memory_tag {};
struct incomplete_tag {};
struct unknown_tag {};

} // namespace

template <> struct microjit::os::os_backend_traits<flat_memory_tag> {
  struct context_type {
    code_range memory{};
    mutable std::atomic<bool> taken{false};
  };

  static std::size_t page_size(reloco::value_ref<const context_type>) noexcept { return 4; }
  static reloco::result<code_range> try_allocate_code(reloco::value_ref<const context_type> ctx,
                                                      std::size_t size) noexcept {
    if (size > ctx->memory.size || ctx->taken.exchange(true)) {
      return reloco::unexpected(reloco::error::allocation_failed);
    }
    return code_range{ctx->memory.base, size};
  }
  static void release_code(reloco::value_ref<const context_type> ctx, code_range) noexcept { ctx->taken = false; }
  static reloco::result<std::uintptr_t> try_open_code(reloco::value_ref<const context_type>,
                                                      code_range range) noexcept {
    return range.base;
  }
  static void close_code(reloco::value_ref<const context_type>, code_range, std::uintptr_t) noexcept {}
  static reloco::result<void> try_synchronize_code(reloco::value_ref<const context_type>, code_range) noexcept {
    return {};
  }
};

template <> struct microjit::os::os_backend_traits<incomplete_tag> {
  struct context_type {};
  static std::size_t page_size(reloco::value_ref<const context_type>) noexcept { return 4096; }
};

namespace {

static_assert(microjit::os::is_os_backend_v<flat_memory_tag>);
static_assert(!microjit::os::is_os_backend_v<incomplete_tag>);
static_assert(!microjit::os::is_os_backend_v<unknown_tag>);

class OsBackend : public ::testing::Test {};

TEST_F(OsBackend, SystemWithoutMmuFitsTheContract) {
  using traits = microjit::os::os_backend_traits<flat_memory_tag>;
  traits::context_type context{};
  context.memory = code_range{0x20000000U, 256};
  const reloco::value_ref<const traits::context_type> ctx(context);

  const auto range = traits::try_allocate_code(ctx, 64);
  ASSERT_TRUE(range.has_value());
  EXPECT_FALSE(traits::try_allocate_code(ctx, 64).has_value());

  const auto view = traits::try_open_code(ctx, range.value());
  ASSERT_TRUE(view.has_value());
  EXPECT_EQ(view.value(), range.value().base);
  traits::close_code(ctx, range.value(), view.value());
  EXPECT_TRUE(traits::try_synchronize_code(ctx, range.value()).has_value());

  traits::release_code(ctx, range.value());
  EXPECT_TRUE(traits::try_allocate_code(ctx, 64).has_value());
}

} // namespace
