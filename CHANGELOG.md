# Changelog

## Unreleased

- Project scaffold: header-only CMake package, optional shared library, OS backend contract, and the design of the IR.
- `ir/type.hpp`, `ir/profile.hpp`, `ir/eval.hpp`: IR types, profiles, and the integer operations on numbers.
- `ir/module.hpp`, `ir/builder.hpp`, `ir/verifier.hpp`: the IR in memory, building it from C++, and checking it.
- `ir/text.hpp`: the IR as text, a printer and a parser.
- `ir/interpreter.hpp`: the reference interpreter, which runs verified IR without generating code.
- `os/linux.hpp`: the OS backend for Linux programs.
- `os/flat_memory.hpp`: the backend for systems without an MMU, such as firmware. It needs neither locks nor a system,
  and cleans the caches of Cortex-M CPUs that have them. On RISC-V it uses `fence.i`.
- `arch/x86_64/encoder.hpp`: machine code for x86-64.
- `arch/aarch64/encoder.hpp`: machine code for AArch64.
- `arch/riscv/encoder.hpp`: machine code for RISC-V with 32 or 64 bits.
- `arch/thumb/encoder.hpp`: machine code for Cortex-M from Armv7-M on, in the shortest form.
- `ir/optimizer.hpp`: an optimizer for any target. It folds constants, shares results, forwards loads and stores by
  region, and removes dead code, stores, branches and block parameters. It moves what does not change out of loops, and
  keeps cells of regions that are declared `private` in values while a loop runs.
- `ir/lower_long.hpp`: replaces `i64` by pairs of `i32`, for targets with 32-bit registers.
- `codegen/x86_64.hpp`: the code generator for x86-64, with the register allocation in `codegen/allocation.hpp`, which
  avoids moves for arguments, calls and loops.
- `codegen/thumb.hpp`: the code generator for Cortex-M from Armv7-M on, with Arm's calling convention for C++.
- `codegen/aarch64.hpp`: the code generator for AArch64. It shares the order of blocks, moves, branches and slow blocks
  with the one for Cortex-M, in `codegen/generator.hpp`.
- `codegen/riscv.hpp`: the code generators for RISC-V with 64 and with 32 bits. They use Zba, Zbb and Zicond if they are
  told that the CPU has them.
- `codegen/selection.hpp`: finds the operations that the instruction using them can do as well, for any target. On
  x86-64, addresses with a shifted index, shifted sums, and comparisons, also with memory.
- `switch`, in the builder, the text format and on every target: `codegen/switching.hpp` makes tables of jumps where the
  numbers are close together, and otherwise compares by halves.
- `call_indirect` and `tail_call_indirect`: calls of an address, in the way that a function of the module is called.
- `stack_slot`, for memory in the frame of a function, and `ptrtoint` and `inttoptr`.
- `link @next = @resolver`: calls and tail calls whose target can be changed while the code runs, with
  `placed_code::try_set_link` and `try_reset_link`.
- `builder::declare`, `set` and `get`: variables, so that a frontend does not have to work out the parameters of blocks.
- `builder::declare_home`: variables that are places in memory, such as guest registers. They are kept in values, and
  loaded and stored only where it matters.
- Fixed: the optimizer lost a loop with two entries if one of them turned out never to be taken.
- `codegen/placement.hpp`: puts generated code into executable memory, through an OS backend.
- Atomic loads, stores, read-modify-write operations, compare-and-exchange and fences, in the builder, the text format,
  the interpreter, the optimizer and on every target. A slow block may now have two results. New options:
  `aarch64_options::lse` for the atomics of Armv8.1, and `riscv_options::a`, which is on, for the extension A.
