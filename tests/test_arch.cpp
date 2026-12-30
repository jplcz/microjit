// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <microjit/arch/arch.hpp>

#include <gtest/gtest.h>

namespace {

using microjit::arch::arch_id;

class Arch : public ::testing::Test {};

TEST_F(Arch, HostIsKnownAndHasThisProgramsPointers) {
  const auto host = microjit::arch::host_arch();
  ASSERT_TRUE(host.has_value());
  EXPECT_EQ(microjit::arch::pointer_size(host.value()), sizeof(void *));
}

TEST_F(Arch, Names) {
  EXPECT_TRUE(microjit::arch::arch_name(arch_id::x86_64) == "x86_64");
  EXPECT_TRUE(microjit::arch::arch_name(arch_id::thumb) == "thumb");
  EXPECT_TRUE(microjit::arch::arch_name(arch_id::riscv32) == "riscv32");
}

} // namespace
