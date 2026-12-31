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
