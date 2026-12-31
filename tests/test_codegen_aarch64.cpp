// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "codegen_checks.hpp"

#include <microjit/codegen/aarch64.hpp>
#include <microjit/codegen/machine_code.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/verifier.hpp>

#include <reloco/default_allocator.hpp>
#include <reloco/expected.hpp>
#include <reloco/lifetime.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace {

namespace codegen = microjit::codegen;
namespace ir = microjit::ir;

struct aarch64 {
  using options = codegen::aarch64_options;
  static reloco::expected<codegen::machine_code, ir::problem> compile(const ir::module &m, const options &o) {
    return codegen::try_compile_aarch64(m, reloco::default_allocator(), o);
  }
};

class CodegenAarch64 : public ::testing::Test {};

// Generating is possible on every host.
TEST_F(CodegenAarch64, RefusesWhatItCannotDo) { microjit_test::check_refusals<aarch64>(8); }
TEST_F(CodegenAarch64, SourcePositions) { microjit_test::check_source_positions<aarch64>(); }

/// How many instructions of `text` are `pattern` where `mask` has ones.
std::size_t count_instructions(const std::string &text, std::uint32_t mask, std::uint32_t pattern) {
  const ir::module m = microjit_test::parsed(text);
  const auto code = codegen::try_compile_aarch64(m, reloco::default_allocator());
  EXPECT_TRUE(code.has_value()) << code.error().message;
  std::size_t count = 0;
  for (std::size_t i = 0; i + 3U < code.value().bytes.size(); i += 4U) {
    std::uint32_t one = 0;
    for (std::size_t k = 0; k < 4U; ++k) {
      one |= std::uint32_t{code.value().bytes[i + k]} << 8U * k;
    }
    count += (one & mask) == pattern ? 1U : 0U;
  }
  return count;
}

TEST_F(CodegenAarch64, UsesWhatInstructionsCanDo) {
  // add w0, w0, w1, lsl #3
  EXPECT_EQ(count_instructions("profile kernel.1 func @f(%a: i32, %b: i32) -> i32 {\n"
                               "^e: %c = shl.i32 %b, 3 %d = add.i32 %a, %c ret %d }",
                               0xFFFFFFFFU, 0x0B010C00U),
            1U);
  // ldr x0, [x0, x1, lsl #3]
  EXPECT_EQ(count_instructions("profile kernel.1 region @mem func @f(%a: ptr, %b: i64) -> i64 {\n"
                               "^e: %c = shl.i64 %b, 3 %p = ptradd %a, %c %d = load.i64 @mem, %p, le ret %d }",
                               0xFFFFFFE0U, 0xF8617800U),
            1U);
  // cbz or cbnz, and nothing to save in a function without calls
  const std::string zero = "profile kernel.1 func @f(%a: i64) -> i64 {\n"
                           "^e: %z = icmp.eq.i64 %a, 0 br_if %z, ^x, ^y ^x: ret 5 ^y: ret %a }";
  EXPECT_EQ(count_instructions(zero, 0xFE00001FU, 0xB4000000U), 1U);
  EXPECT_EQ(count_instructions(zero, 0xFFC003E0U, 0xA98003E0U), 0U);
}

TEST_F(CodegenAarch64, OrderOfMemory) {
  using all = std::vector<std::uint32_t>;
  // Which instruction it is, without its registers.
  const auto order = [](const std::string &operation, bool lse) {
    aarch64::options options;
    options.lse = lse;
    all found = microjit_test::order_of_memory<aarch64, std::uint32_t>(
        operation,
        [](std::uint32_t i) {
          return (i & 0x3F000000U) == 0x08000000U || (i & 0x3F200C00U) == 0x38200000U ||
                 (i & 0xFFFFF0FFU) == 0xD50330BFU;
        },
        options);
    for (std::uint32_t &each : found) {
      each = (each & 0xFF000000U) == 0xD5000000U ? each : each & 0xFFE0FC00U;
    }
    return found;
  };
  for (const bool lse : {false, true}) {
    EXPECT_EQ(order("%x = atomic_load.i32 @m, %p, relaxed", lse), all{});
    EXPECT_EQ(order("%x = atomic_load.i32 @m, %p, acquire", lse), all{0x88C0FC00U}); // ldar
    EXPECT_EQ(order("%x = atomic_load.i32 @m, %p, seq_cst", lse), all{0x88C0FC00U});
    EXPECT_EQ(order("atomic_store.i32 @m, %a, %p, relaxed", lse), all{});
    EXPECT_EQ(order("atomic_store.i32 @m, %a, %p, release", lse), all{0x8880FC00U}); // stlr
    EXPECT_EQ(order("atomic_store.i32 @m, %a, %p, seq_cst", lse), all{0x8880FC00U});
    EXPECT_EQ(order("fence acquire", lse), all{0xD50339BFU});
    EXPECT_EQ(order("fence release", lse), all{0xD5033BBFU});
    EXPECT_EQ(order("fence acq_rel", lse), all{0xD5033BBFU});
    EXPECT_EQ(order("fence seq_cst", lse), all{0xD5033BBFU});
  }
  const std::string change = "%x = atomic_rmw.add.i32 @m, %a, %p, ";
  const std::string exchange = "%x, %d = atomic_cmpxchg.i32 @m, %a, %b, %p, ";
  for (const std::string &each : {change, exchange}) { // ldxr, ldaxr; stxr, stlxr
    EXPECT_EQ(order(each + "relaxed", false), (all{0x88407C00U, 0x88007C00U}));
    EXPECT_EQ(order(each + "acquire", false), (all{0x8840FC00U, 0x88007C00U}));
    EXPECT_EQ(order(each + "release", false), (all{0x88407C00U, 0x8800FC00U}));
    EXPECT_EQ(order(each + "acq_rel", false), (all{0x8840FC00U, 0x8800FC00U}));
    EXPECT_EQ(order(each + "seq_cst", false), (all{0x8840FC00U, 0x8800FC00U}));
  }
  EXPECT_EQ(order(change + "relaxed", true), all{0xB8200000U});
  EXPECT_EQ(order(change + "acquire", true), all{0xB8A00000U});
  EXPECT_EQ(order(change + "release", true), all{0xB8600000U});
  EXPECT_EQ(order(change + "seq_cst", true), all{0xB8E00000U});
  EXPECT_EQ(order(exchange + "relaxed", true), all{0x88A07C00U});
  EXPECT_EQ(order(exchange + "acquire", true), all{0x88E07C00U});
  EXPECT_EQ(order(exchange + "release", true), all{0x88A0FC00U});
  EXPECT_EQ(order(exchange + "seq_cst", true), all{0x88E0FC00U});
}

#if defined(__aarch64__) && defined(__linux__)

TEST_F(CodegenAarch64, Loop) { microjit_test::check_loop<aarch64>(); }
TEST_F(CodegenAarch64, IntegersAtTheEdges) { microjit_test::check_integers_at_the_edges<aarch64>(); }
TEST_F(CodegenAarch64, FlagsAtTheEdges) { microjit_test::check_flags_at_the_edges<aarch64>(); }
TEST_F(CodegenAarch64, Conversions) { microjit_test::check_conversions<aarch64>(); }
TEST_F(CodegenAarch64, ManyBlockParameters) { microjit_test::check_many_block_parameters<aarch64>(); }
TEST_F(CodegenAarch64, IgnoresGarbageAboveArguments) { microjit_test::check_garbage_above_arguments<aarch64>(); }
TEST_F(CodegenAarch64, ManyArguments) { microjit_test::check_many_arguments<aarch64>(); }
TEST_F(CodegenAarch64, LargeFrames) { microjit_test::check_large_frames<aarch64>(); }
TEST_F(CodegenAarch64, Offsets) { microjit_test::check_offsets<aarch64>(); }
TEST_F(CodegenAarch64, CallsKeepTheStackAlignedAndCutResults) { microjit_test::check_calls<aarch64>(); }
TEST_F(CodegenAarch64, Switches) { microjit_test::check_switches<aarch64>(); }
TEST_F(CodegenAarch64, Dispatch) { microjit_test::check_dispatch<aarch64>(); }
TEST_F(CodegenAarch64, IndirectCalls) { microjit_test::check_indirect_calls<aarch64>(); }
TEST_F(CodegenAarch64, IndirectExternals) { microjit_test::check_indirect_externals<aarch64>(); }
TEST_F(CodegenAarch64, ThreadedCode) { microjit_test::check_threaded_code<aarch64>(); }
TEST_F(CodegenAarch64, Links) { microjit_test::check_links<aarch64>(); }
TEST_F(CodegenAarch64, Variables) { microjit_test::check_variables<aarch64>(200); }
TEST_F(CodegenAarch64, Atomics) { microjit_test::check_atomics<aarch64>(); }
TEST_F(CodegenAarch64, AtomicsAmongManyValues) {
  microjit_test::check_atomics_among_many_values<aarch64>(true);
  microjit_test::check_atomics_among_many_values<aarch64>(false);
}
TEST_F(CodegenAarch64, AtomicsBetweenThreads) { microjit_test::check_atomics_between_threads<aarch64>(50000); }
TEST_F(CodegenAarch64, AtomicsOfArm81) {
  aarch64::options lse;
  lse.lse = true;
  microjit_test::check_atomics<aarch64>(lse);
  microjit_test::check_atomics_between_threads<aarch64>(50000, lse);
}
TEST_F(CodegenAarch64, LinkWhileRunning) { microjit_test::check_link_while_running<aarch64>(); }
TEST_F(CodegenAarch64, ResultsInMemory) { microjit_test::check_results_in_memory<aarch64>(); }
TEST_F(CodegenAarch64, StackSlots) {
  aarch64::options options;
  options.most_frame = 1U << 16U;
  microjit_test::check_stack_slots<aarch64>(20000, 16, options);
  EXPECT_STREQ(microjit_test::refusal<aarch64>(
                   "profile kernel.1 func @f() -> ptr { ^e: %s = stack_slot 0x100000, align 1 ret %s }"),
               "the function needs more stack than allowed");
}
TEST_F(CodegenAarch64, DispatchInMemory) { microjit_test::check_dispatch_in_memory<aarch64>(); }
TEST_F(CodegenAarch64, LongFunction) { microjit_test::check_long_function<aarch64>(); }
TEST_F(CodegenAarch64, RandomPrograms) {
  microjit_test::check_random_programs<aarch64>(200, [](std::uint32_t seed) {
    aarch64::options options;
    options.lse = seed % 2U == 0U;
    return options;
  });
}

#endif

} // namespace
