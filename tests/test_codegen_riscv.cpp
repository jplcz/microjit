// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "codegen_checks.hpp"

#include <microjit/codegen/machine_code.hpp>
#include <microjit/codegen/riscv.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/verifier.hpp>

#include <reloco/default_allocator.hpp>
#include <reloco/expected.hpp>
#include <reloco/lifetime.hpp>

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>

namespace {

namespace codegen = microjit::codegen;
namespace ir = microjit::ir;

struct riscv64 {
  using options = codegen::riscv_options;
  static reloco::expected<codegen::machine_code, ir::problem> compile(const ir::module &m, const options &o) {
    return codegen::try_compile_riscv64(m, reloco::default_allocator(), o);
  }
};

struct riscv32 {
  using options = codegen::riscv_options;
  static reloco::expected<codegen::machine_code, ir::problem> compile(const ir::module &m, const options &o) {
    return codegen::try_compile_riscv32(m, reloco::default_allocator(), o);
  }
};

class CodegenRiscv : public ::testing::Test {};

// Generating is possible on every host.
TEST_F(CodegenRiscv, RefusesWhatItCannotDo) { microjit_test::check_refusals<riscv64>(8); }
TEST_F(CodegenRiscv, RefusesAtomicsWithoutTheExtension) {
  riscv64::options without;
  without.a = false;
  const reloco::string_view text =
      "profile kernel.1 region @m func @f(%p: ptr) { ^e: atomic_store.i8 @m, 1, %p, relaxed ret }";
  EXPECT_STREQ(microjit_test::refusal<riscv64>(text, without), "atomic accesses need the extension A");
  EXPECT_STREQ(microjit_test::refusal<riscv64>(text), "");
}
TEST_F(CodegenRiscv, OrderOfMemory) {
  using all = std::vector<std::uint32_t>;
  // All fences, and what `aq` and `rl` say in the others.
  const auto order = [](const std::string &operation) {
    all found = microjit_test::order_of_memory<riscv64, std::uint32_t>(
        operation, [](std::uint32_t i) { return (i & 0x7FU) == 0x0FU || (i & 0x7FU) == 0x2FU; });
    for (std::uint32_t &each : found) {
      each = (each & 0x7FU) == 0x0FU ? each : each >> 25U & 3U;
    }
    return found;
  };
  constexpr std::uint32_t read_all = 0x0230000F; // fence r, rw
  constexpr std::uint32_t all_write = 0x0310000F;
  constexpr std::uint32_t full = 0x0330000F;
  EXPECT_EQ(order("%x = atomic_load.i32 @m, %p, relaxed"), all{});
  EXPECT_EQ(order("%x = atomic_load.i32 @m, %p, acquire"), all{read_all});
  EXPECT_EQ(order("%x = atomic_load.i32 @m, %p, seq_cst"), (all{full, read_all}));
  EXPECT_EQ(order("atomic_store.i32 @m, %a, %p, relaxed"), all{});
  EXPECT_EQ(order("atomic_store.i32 @m, %a, %p, release"), all{all_write});
  EXPECT_EQ(order("atomic_store.i32 @m, %a, %p, seq_cst"), (all{all_write, full}));
  EXPECT_EQ(order("%x = atomic_rmw.add.i32 @m, %a, %p, relaxed"), all{0});
  EXPECT_EQ(order("%x = atomic_rmw.add.i32 @m, %a, %p, acquire"), all{2});
  EXPECT_EQ(order("%x = atomic_rmw.add.i32 @m, %a, %p, release"), all{1});
  EXPECT_EQ(order("%x = atomic_rmw.add.i32 @m, %a, %p, seq_cst"), all{3});
  const std::string exchange = "%x, %d = atomic_cmpxchg.i32 @m, %a, %b, %p, ";
  const std::string small = "%x = atomic_rmw.xchg.i8 @m, 1, %p, ";
  for (const std::string &each : {exchange, small}) {
    EXPECT_EQ(order(each + "relaxed"), (all{0, 0}));
    EXPECT_EQ(order(each + "acquire"), (all{2, 0}));
    EXPECT_EQ(order(each + "release"), (all{0, 1}));
    EXPECT_EQ(order(each + "acq_rel"), (all{2, 1}));
    EXPECT_EQ(order(each + "seq_cst"), (all{3, 1}));
  }
  EXPECT_EQ(order("fence acquire"), all{read_all});
  EXPECT_EQ(order("fence release"), all{all_write});
  EXPECT_EQ(order("fence acq_rel"), all{0x8330000F}); // fence.tso
  EXPECT_EQ(order("fence seq_cst"), all{full});
}
TEST_F(CodegenRiscv, SourcePositions) { microjit_test::check_source_positions<riscv64>(); }

// Code for 32 bits is run by the firmware in tests/firmware/.
TEST_F(CodegenRiscv, RefusesWhatItCannotDoWith32Bits) {
  EXPECT_STREQ(microjit_test::refusal<riscv32>(
                   "profile kernel.1 func @f() -> (i64, i64, i64, i64, i32) { ^e: ret 1, 2, 3, 4, 5 }"),
               "the function has more results than there are registers for them");
  EXPECT_STREQ(
      microjit_test::refusal<riscv32>("profile kernel.1 func @f() -> i64 { ^e: tail_call @g(1, 2, 3, 4, 5) }\n"
                                      "func @g(%a: i64, %b: i64, %c: i64, %d: i64, %e: i32) -> i64 { ^e: ret %a }"),
      "the tail call passes more arguments on the stack than its function was given");
  riscv32::options tight;
  tight.most_frame = 0;
  EXPECT_STREQ(microjit_test::refusal<riscv32>("profile kernel.1 external @g() func @f() { ^e: call @g() ret }", tight),
               "the function needs more stack than allowed");
}
TEST_F(CodegenRiscv, SourcePositionsWith32Bits) { microjit_test::check_source_positions<riscv32>(); }

#if defined(__riscv) && __riscv_xlen == 64 && defined(__linux__)

/// What RVA23 has.
riscv64::options everything() {
  riscv64::options o;
  o.zba = true;
  o.zbb = true;
  o.zicond = true;
  return o;
}

TEST_F(CodegenRiscv, Loop) { microjit_test::check_loop<riscv64>(); }
TEST_F(CodegenRiscv, IntegersAtTheEdges) { microjit_test::check_integers_at_the_edges<riscv64>(); }
TEST_F(CodegenRiscv, IntegersAtTheEdgesWithExtensions) {
  microjit_test::check_integers_at_the_edges<riscv64>(everything());
}
TEST_F(CodegenRiscv, FlagsAtTheEdges) { microjit_test::check_flags_at_the_edges<riscv64>(); }
TEST_F(CodegenRiscv, FlagsAtTheEdgesWithExtensions) { microjit_test::check_flags_at_the_edges<riscv64>(everything()); }
TEST_F(CodegenRiscv, Conversions) { microjit_test::check_conversions<riscv64>(); }
TEST_F(CodegenRiscv, ConversionsWithExtensions) { microjit_test::check_conversions<riscv64>(everything()); }
TEST_F(CodegenRiscv, ManyBlockParameters) { microjit_test::check_many_block_parameters<riscv64>(); }
TEST_F(CodegenRiscv, IgnoresGarbageAboveArguments) { microjit_test::check_garbage_above_arguments<riscv64>(); }
TEST_F(CodegenRiscv, ManyArguments) { microjit_test::check_many_arguments<riscv64>(); }
TEST_F(CodegenRiscv, LargeFrames) { microjit_test::check_large_frames<riscv64>(); }
TEST_F(CodegenRiscv, Offsets) { microjit_test::check_offsets<riscv64>(); }
TEST_F(CodegenRiscv, CallsKeepTheStackAlignedAndCutResults) { microjit_test::check_calls<riscv64>(); }
TEST_F(CodegenRiscv, Switches) { microjit_test::check_switches<riscv64>(); }
TEST_F(CodegenRiscv, Dispatch) { microjit_test::check_dispatch<riscv64>(); }
TEST_F(CodegenRiscv, IndirectCalls) { microjit_test::check_indirect_calls<riscv64>(); }
TEST_F(CodegenRiscv, IndirectExternals) { microjit_test::check_indirect_externals<riscv64>(); }
TEST_F(CodegenRiscv, ThreadedCode) { microjit_test::check_threaded_code<riscv64>(); }
TEST_F(CodegenRiscv, Links) { microjit_test::check_links<riscv64>(); }
TEST_F(CodegenRiscv, Variables) { microjit_test::check_variables<riscv64>(200); }
TEST_F(CodegenRiscv, Atomics) { microjit_test::check_atomics<riscv64>(); }
TEST_F(CodegenRiscv, AtomicsAmongManyValues) {
  microjit_test::check_atomics_among_many_values<riscv64>(true);
  microjit_test::check_atomics_among_many_values<riscv64>(false);
}
TEST_F(CodegenRiscv, AtomicsBetweenThreads) { microjit_test::check_atomics_between_threads<riscv64>(50000); }
TEST_F(CodegenRiscv, LinkWhileRunning) { microjit_test::check_link_while_running<riscv64>(); }
TEST_F(CodegenRiscv, ResultsInMemory) { microjit_test::check_results_in_memory<riscv64>(); }
TEST_F(CodegenRiscv, StackSlots) {
  riscv64::options options;
  options.most_frame = 1U << 16U;
  microjit_test::check_stack_slots<riscv64>(20000, 16, options);
  EXPECT_STREQ(microjit_test::refusal<riscv64>(
                   "profile kernel.1 func @f() -> ptr { ^e: %s = stack_slot 0x100000, align 1 ret %s }"),
               "the function needs more stack than allowed");
}
TEST_F(CodegenRiscv, DispatchInMemory) { microjit_test::check_dispatch_in_memory<riscv64>(); }
TEST_F(CodegenRiscv, LongFunction) { microjit_test::check_long_function<riscv64>(); }
TEST_F(CodegenRiscv, RandomPrograms) {
  const riscv64::options all = everything();
  microjit_test::check_random_programs<riscv64>(
      200, [&all](std::uint32_t seed) { return seed % 2U == 0U ? all : riscv64::options{}; });
}

#endif

} // namespace
