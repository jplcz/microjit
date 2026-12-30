// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

#include <microjit/ir/profile.hpp>
#include <microjit/ir/type.hpp>

#include <gtest/gtest.h>

namespace {

using namespace microjit::ir;

class IrProfile : public ::testing::Test {};

TEST_F(IrProfile, OnlyApplicationsHaveFloats) {
  const group_set floats = group::float_ | group::double_;
  EXPECT_TRUE(profiles::application_1.required.contains(floats));
  for (const auto &p : {profiles::embedded_1, profiles::kernel_1}) {
    EXPECT_FALSE((p.required | p.optional).intersects(floats));
    EXPECT_FALSE(try_enable(p, group::float_).has_value());
  }
}

TEST_F(IrProfile, OptionalGroupsAreEnabledOnRequest) {
  EXPECT_FALSE(try_enable(profiles::kernel_1).value().contains(group::atomic_long));
  const auto more = try_enable(profiles::kernel_1, group::atomic_long);
  ASSERT_TRUE(more.has_value());
  EXPECT_TRUE(more.value().contains(group::base | group::long_ | group::atomic_long));
  // Asking for what is there anyway is no mistake.
  EXPECT_TRUE(try_enable(profiles::kernel_1, group::long_).has_value());
}

TEST_F(IrProfile, RequiredAndOptionalAreDisjoint) {
  for (const auto &p : {profiles::embedded_1, profiles::kernel_1, profiles::application_1}) {
    EXPECT_FALSE(p.required.intersects(p.optional));
    EXPECT_TRUE(p.required.contains(group::base));
  }
}

TEST_F(IrProfile, FoundByName) {
  const auto found = find_profile("application", 1);
  ASSERT_TRUE(found.has_value());
  EXPECT_TRUE(found.value().required == profiles::application_1.required);
  EXPECT_FALSE(find_profile("application", 2).has_value());
  EXPECT_FALSE(find_profile("desktop", 1).has_value());
}

TEST_F(IrProfile, TypesNeedGroups) {
  EXPECT_EQ(required_group(type::i32), group::base);
  EXPECT_EQ(required_group(type::ptr), group::base);
  EXPECT_EQ(required_group(type::i64), group::long_);
  EXPECT_EQ(required_group(type::f64), group::double_);
  EXPECT_TRUE(type_name(type::f32) == "f32");
  EXPECT_TRUE(group_name(group::long_) == "long");
}

} // namespace
