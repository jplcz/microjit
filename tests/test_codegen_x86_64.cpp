// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#include "codegen_checks.hpp"

#include <microjit/codegen/machine_code.hpp>
#include <microjit/codegen/x86_64.hpp>
#include <microjit/ir/module.hpp>
#include <microjit/ir/verifier.hpp>

#include <reloco/default_allocator.hpp>
#include <reloco/expected.hpp>
#include <reloco/lifetime.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace {

namespace codegen = microjit::codegen;
namespace ir = microjit::ir;

struct x86_64 {
  using options = codegen::x86_64_options;
  static reloco::expected<codegen::machine_code, ir::problem> compile(const ir::module &m, const options &o) {
    return codegen::try_compile_x86_64(m, reloco::default_allocator(), o);
  }
};

class CodegenX86 : public ::testing::Test {};

// Generating is possible on every host.
TEST_F(CodegenX86, RefusesWhatItCannotDo) { microjit_test::check_refusals<x86_64>(6); }
TEST_F(CodegenX86, SourcePositions) { microjit_test::check_source_positions<x86_64>(); }

// Only a store before a load can be late: `xchg` and `mfence` are for that. All that is locked is in order.
TEST_F(CodegenX86, OrderOfMemory) {
  const auto has = [](const std::string &operation, const std::vector<std::uint8_t> &wanted) {
    const std::vector<std::uint8_t> code =
        microjit_test::order_of_memory<x86_64, std::uint8_t>(operation, [](std::uint8_t) { return true; });
    return std::search(code.begin(), code.end(), wanted.begin(), wanted.end()) != code.end();
  };
  const std::vector<std::uint8_t> late{0x0F, 0xAE, 0xF0};
  EXPECT_TRUE(has("fence seq_cst", late));
  EXPECT_FALSE(has("fence acq_rel", late));
  const std::vector<std::uint8_t> exchange{0x87};
  EXPECT_TRUE(has("atomic_store.i32 @m, %a, %p, seq_cst", exchange));
  EXPECT_FALSE(has("atomic_store.i32 @m, %a, %p, release", exchange));
  const std::vector<std::uint8_t> locked{0xF0};
  const std::vector<std::string> operations{"add", "and", "umin"};
  for (const std::string &each : operations) {
    EXPECT_TRUE(has("%x = atomic_rmw." + each + ".i32 @m, %a, %p, relaxed %y = add.i32 %x, 1", locked));
    EXPECT_TRUE(has("%x = atomic_rmw." + each + ".i32 @m, %a, %p, relaxed", locked));
  }
  EXPECT_TRUE(has("%x, %d = atomic_cmpxchg.i32 @m, %a, %b, %p, relaxed", locked));
}

#if defined(__x86_64__) && defined(__linux__)

/// Everything that the generator can use of this CPU.
x86_64::options this_cpu() {
  x86_64::options o;
  RELOCO_UNSAFE("a builtin that takes the names of features") {
    o.popcnt = __builtin_cpu_supports("popcnt") != 0;
    o.bmi1 = __builtin_cpu_supports("bmi") != 0;
    o.lzcnt = __builtin_cpu_supports("lzcnt") != 0;
  }
  return o;
}

TEST_F(CodegenX86, Loop) { microjit_test::check_loop<x86_64>(); }
TEST_F(CodegenX86, IntegersAtTheEdges) { microjit_test::check_integers_at_the_edges<x86_64>(); }
TEST_F(CodegenX86, IntegersAtTheEdgesOnThisCpu) { microjit_test::check_integers_at_the_edges<x86_64>(this_cpu()); }
TEST_F(CodegenX86, FlagsAtTheEdges) { microjit_test::check_flags_at_the_edges<x86_64>(); }
TEST_F(CodegenX86, Conversions) { microjit_test::check_conversions<x86_64>(); }
TEST_F(CodegenX86, ManyBlockParameters) { microjit_test::check_many_block_parameters<x86_64>(); }
TEST_F(CodegenX86, IgnoresGarbageAboveArguments) { microjit_test::check_garbage_above_arguments<x86_64>(); }
TEST_F(CodegenX86, ManyArguments) { microjit_test::check_many_arguments<x86_64>(); }
TEST_F(CodegenX86, LargeFrames) { microjit_test::check_large_frames<x86_64>(); }
TEST_F(CodegenX86, Offsets) { microjit_test::check_offsets<x86_64>(); }
TEST_F(CodegenX86, CallsKeepTheStackAlignedAndCutResults) { microjit_test::check_calls<x86_64>(); }
TEST_F(CodegenX86, Switches) { microjit_test::check_switches<x86_64>(); }
TEST_F(CodegenX86, Dispatch) { microjit_test::check_dispatch<x86_64>(); }
TEST_F(CodegenX86, IndirectCalls) { microjit_test::check_indirect_calls<x86_64>(); }
TEST_F(CodegenX86, IndirectExternals) { microjit_test::check_indirect_externals<x86_64>(); }
TEST_F(CodegenX86, ThreadedCode) { microjit_test::check_threaded_code<x86_64>(); }
TEST_F(CodegenX86, Links) { microjit_test::check_links<x86_64>(); }
TEST_F(CodegenX86, Variables) { microjit_test::check_variables<x86_64>(200); }
TEST_F(CodegenX86, Atomics) { microjit_test::check_atomics<x86_64>(); }
TEST_F(CodegenX86, AtomicsAmongManyValues) {
  microjit_test::check_atomics_among_many_values<x86_64>(true);
  microjit_test::check_atomics_among_many_values<x86_64>(false);
}
TEST_F(CodegenX86, AtomicsBetweenThreads) { microjit_test::check_atomics_between_threads<x86_64>(100000); }
TEST_F(CodegenX86, LinkWhileRunning) { microjit_test::check_link_while_running<x86_64>(); }
TEST_F(CodegenX86, ResultsInMemory) { microjit_test::check_results_in_memory<x86_64>(); }
TEST_F(CodegenX86, StackSlots) {
  x86_64::options options;
  options.most_frame = 1U << 16U;
  microjit_test::check_stack_slots<x86_64>(20000, 16, options);
  EXPECT_STREQ(microjit_test::refusal<x86_64>(
                   "profile kernel.1 func @f() -> ptr { ^e: %s = stack_slot 0x100000, align 1 ret %s }"),
               "the function needs more stack than allowed");
}
TEST_F(CodegenX86, DispatchInMemory) { microjit_test::check_dispatch_in_memory<x86_64>(); }
TEST_F(CodegenX86, LongFunction) { microjit_test::check_long_function<x86_64>(); }
TEST_F(CodegenX86, RandomPrograms) {
  const x86_64::options modern = this_cpu();
  microjit_test::check_random_programs<x86_64>(
      400, [&modern](std::uint32_t seed) { return seed % 2U == 0U ? modern : x86_64::options{}; });
}

#endif

} // namespace
