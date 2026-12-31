<!--
SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>

SPDX-License-Identifier: BSD-2-Clause
-->

# The microjit IR

**Status: being implemented.** In `microjit/ir/` there are types, profiles, the integer operations on numbers
(`eval.hpp`), the module with its builder and verifier (`module.hpp`, `builder.hpp`, `verifier.hpp`), the text format
(`text.hpp`), the reference interpreter (`interpreter.hpp`) and an optimizer (`optimizer.hpp`). `microjit/codegen/` has
the code generators for x86-64, AArch64, RISC-V (64 and 32 bits) and Cortex-M. Still missing in these is floating
point. The rest is a proposal.
[Section 14](#14-decisions) lists what is decided and what is still open.

This document defines the *input* of microjit: the intermediate representation (IR) that a program hands over to get
machine code back. It covers what the IR can say, what each operation means, how a frontend builds it, and how it is
stored. Instruction selection and register allocation are only mentioned where they constrain the IR.

## 1. What it is for

Two kinds of programs produce this IR:

- **An interpreter** that wants its hot code compiled: a bytecode VM, a packet filter, a rules engine. It has
  structured operations on locals and a stack.
- **A dynamic recompiler** that runs code of another CPU: an instruction-set simulator or an emulator. It has a guest
  register file in memory, guest memory that needs checks, and a guest program that may do anything, including
  overwriting its own code.

A recompiler that turns basic blocks of RV32 code into x86-64 code sets the minimum:

| Such a recompiler needs | In this IR |
|---|---|
| Leave a block *before* an instruction it cannot do, with guest state exact | `guard` and exit blocks (section 6) |
| Bounds and alignment checks on guest memory | ordinary comparisons and `guard` |
| RISC-V results for division by zero and overflow | the definition of `sdiv`, `udiv`, `srem`, `urem` (section 5) |
| Calls into the float model for bit-exact results and flags | `call` with declared effects (section 8) |
| Have the engine do a load or store that is not plain memory (`region_access`), then go on, or stop | slow blocks (section 6) |
| Detect stores into code that was translated | a load from the code map and a `guard` |
| Return the next pc and a reason | functions with several results |
| Not yet: guest registers kept in host registers, blocks linked to each other | SSA values, `tail_call` through links |

The constraints come from where microjit runs. It must work inside a kernel or firmware: memory only from the caller's
allocator, no exceptions, no floating-point registers used by the compiler itself, bounded stack, every failure
returned as a `reloco::result`. The input is also often derived from code nobody trusts.

## 2. Principles

1. **LLVM's model, much smaller.** Typed SSA values, functions, basic blocks, explicit memory operations, signedness in
   the operation and not in the type. Someone who reads LLVM IR reads this.
2. **No undefined behaviour in computation.** Every arithmetic operation has one defined result for every input, the
   same on every target. There is no `undef`, no `poison`, and no flag that promises "this does not overflow". A guest
   program chooses the operands, so a rule like "shift amounts must be below 32" would be a hole, not an optimization.
3. **Memory is the only danger.** An access to a bad address is the frontend's bug and does what the machine does. The
   checks that keep a guest inside its memory are visible in the IR. microjit is not a sandbox by itself.
4. **The IR does not depend on the host.** The one thing that varies is the size of `ptr`. A target that lacks an
   operation gets a longer sequence or a helper call, or refuses the module's profile (section 3); the meaning
   never changes.
5. **Cheap to build.** One pass over the source, append-only, no use lists to maintain. Convenience belongs in the
   builder (section 9), so that backends see few constructs.

### Alternatives considered

| Alternative | Why not |
|---|---|
| LLVM IR itself | Needs LLVM: far too large for a kernel or firmware, allocates freely, and its undefined behaviour is a trap for untrusted input |
| WebAssembly or BPF | Easy to verify, but a stack or a fixed register file throws away what the frontend knows, and side exits and tail calls through patchable links do not fit |
| QEMU's TCG ops | Close in purpose. Mutable temporaries make optimization across blocks harder |
| Cranelift's CLIF | The closest relative, and block parameters come from there. It is written in Rust, and much larger than what is needed here |

## 3. Structure

```
module
  profile      application.1            which operations it may use
  regions      @ctx, @mem, ...          what memory accesses may alias
  externals    @float_op, ...           host functions that code may call
  functions    @block_10000040, ...
    blocks     ^entry, ^loop, ...
      instructions
```

A **module** is the unit of compilation. A **function** is the unit that can be called, linked to and released. A
recompiler typically makes one function per translated fragment; an interpreter, one per bytecode function or trace.

Every function starts at its first block, and each block ends in exactly one terminator. The control-flow graph may
be irreducible, since recompiled code often is.

### Profiles: which operations a module may use

Not every place that runs microjit can do everything: a kernel has no floating point, a microcontroller no 64-bit
atomics. RISC-V solves this for hardware with extensions and *profiles* such as RVA23, which lists what every
application processor must have and what is optional. The IR does the same. Operations belong to
**groups**, and a **profile** is a named, numbered set of groups that everybody can rely on:

| Group | Operations |
|---|---|
| `base` | `i1` to `i32`, `ptr`, integer operations, memory, control flow, calls, guards, slow blocks |
| `long` | `i64` in all of these |
| `atomic` | Atomics up to 32 bits, `fence` |
| `atomic_long` | Atomics on `i64` |
| `float` `double` | `f32`, `f64` and their operations |
| `vector` | `v128` (planned) |
| `fault` | `on_fault` (planned; needs an OS backend that reports faults) |

| Profile | Groups | Optional | Meant for |
|---|---|---|---|
| `embedded.1` | `base` | `long` `atomic` | Microcontrollers and small 32-bit systems |
| `kernel.1` | `base` `long` `atomic` | `atomic_long` `fault` | Kernels, where nobody has saved the FPU state |
| `application.1` | `base` `long` `atomic` `atomic_long` `float` `double` | `vector` `fault` | Programs on application processors |

- A module starts with the profile it is written for, and any optional groups: `profile application.1 + vector`. The
  verifier refuses an operation outside of them, so a module that verifies does not fail later for a missing one.
- A code generator says which profiles and groups it supports on a given CPU. It may do so only if it implements **all**
  of their operations, whether by an instruction, a sequence or a helper. A frontend asks before it starts, and
  `compile` refuses a module that needs more.
- Which operations are *fast* is a separate question with a separate answer: `target.is_native(op, type)`. It
  influences what a frontend generates, never what is allowed.
- A published profile never changes. New operations form new groups, and a later profile (`application.2`) contains
  everything its predecessor requires and may make optional groups mandatory, as RVA23 did with vectors. So a text file
  or a frontend written for `application.1` works wherever `application.2` is supported.
- Only the application profile has floating point. That also protects a kernel: a float operation is an error there,
  instead of silently corrupting the registers of the interrupted program.

**Guests with RISC-V profiles.** The same table answers how much of a recompiled guest can be expressed directly.
`application.1` is meant to cover what an RVA22 or RVA23 program uses most:

| Extension | In the IR |
|---|---|
| I, M | One operation each, or two; division has the same results |
| Zba, Zbb, Zbs, Zicond | One to three operations (`shl` and `add`, `clz`, `rotr`, `bswap`, `select`, ...); `orc.b` is a longer sequence or a helper |
| A | `atomic_rmw`; `lr`/`sc` through a helper |
| F, D | Directly if the guest's flags and rounding modes are ignored, else through helpers |
| Zfhmin, Zfa | Helpers |
| V (RVA23) | Helpers until the `vector` group exists |
| Zicsr, Zicbom, Zawrs, `ecall`, `wfi` | Calls to the engine |

### Block parameters instead of phi

A value that depends on where control came from is a **parameter of the block**, and each branch passes arguments:

```
^loop(%i: i32, %sum: i32):            ; LLVM: %i = phi i32 [0, %entry], [%i2, %loop]
  %sum2 = add.i32 %sum, %i
  %i2   = add.i32 %i, 1
  %more = icmp.ult.i32 %i2, %n
  br_if %more, ^loop(%i2, %sum2), ^done(%sum2)
```

The expressive power is that of phi nodes. The advantages are practical. There is no rule that phis come first and are
evaluated at once, no list of predecessors to keep in step, and the entry block's parameters are simply the function's.

An ordinary SSA value may be used wherever its definition dominates the use; it need not be passed along.

### Constants

Constants are values, not instructions. They have a type, belong to the function, and are written in place in the text
(`add.i32 %i, 1`). Float constants are given as bits, so the compiler never needs a floating-point register to handle
one. `sym @name` is the address of an external; it stays symbolic until the code is placed, so code can be produced on
one machine for another.

## 4. Types

| Type | Meaning |
|---|---|
| `i1` | A truth value: the result of a comparison, the condition of `br_if`, `guard` and `select` |
| `i8` `i16` `i32` `i64` | Integers without a sign |
| `f32` `f64` | IEEE 754 binary32 and binary64 |
| `ptr` | An address of the machine the code runs on: 32 or 64 bits |

- All integer types can be used in all integer operations. For 32-bit targets, `ir/lower_long.hpp` replaces `i64` by pairs of `i32`.
- `ptr` is opaque, as in modern LLVM. A **guest** address is an integer, never a `ptr`; mixing the two is a type error.
- `i64`, `f32` and `f64` can only be used in a module whose profile has them (section 3).
- 128-bit vectors (`v128`, with the lane type in the operation: `add.i32x4`) are planned for guests with a vector unit.
  The encoding keeps room for them. They are not part of the first version.

## 5. Operations

Types are written after the operation. Unless noted, operands and the result have that type.

### Integers

| Operation | Result |
|---|---|
| `add` `sub` `mul` `neg` | Wraps modulo 2^N |
| `umulh` `smulh` | The upper half of the full product |
| `udiv` `sdiv` `urem` `srem` | See below |
| `and` `or` `xor` `not` | |
| `shl` `lshr` `ashr` `rotl` `rotr` | The amount is taken modulo N |
| `umin` `umax` `smin` `smax` | |
| `clz` `ctz` `popcnt` `bswap` | `clz` and `ctz` of 0 are N; `bswap` needs at least `i16` |
| `icmp.<cond>` | `i1`; `eq ne ult ule ugt uge slt sle sgt sge` |
| `add_carry a, b, c` | Two results: the sum, and the carry as `i1`. `c` is `i1` |
| `sub_borrow a, b, c` | Two results: the difference and the borrow |
| `sadd_overflow` `ssub_overflow` `smul_overflow` `umul_overflow` | Two results: the wrapped value, and whether it wrapped |
| `select c, a, b` | `a` if `c`, else `b`; any type |

**Division** never traps:

| | `udiv` | `urem` | `sdiv` | `srem` |
|---|---|---|---|---|
| divisor 0 | all ones | the dividend | -1 | the dividend |
| least value / -1 | | | the least value | 0 |

These are RISC-V's rules. On RISC-V they cost nothing, and elsewhere a compare and a select. A trapping division is not
offered because on x86 it would raise `#DE` wherever the JIT code runs, in a kernel too. A frontend whose language
raises an error puts a `guard` in front, and the backend drops its own check where such a guard, or a constant divisor,
shows that the case cannot occur.

### Conversions

| Operation | Meaning |
|---|---|
| `zext.T` `sext.T` `trunc.T` | To a wider or narrower integer type `T`. `zext` and `sext` accept `i1` |
| `bitcast.T` | Between `i32` and `f32`, `i64` and `f64`: same bits |
| `fcvt.T` | Between `f32` and `f64` |
| `sitofp.T` `uitofp.T` | Integer to float, rounded to nearest even |
| `fptosi.T` `fptoui.T` | Float to integer, toward zero. Out of range gives the nearest limit, NaN gives 0 |
| `ptrtoint.T` `inttoptr` | Addresses as numbers, and back: cut or zero-extended, as the sizes need. `i64` holds any address |

### Floating point

`fadd` `fsub` `fmul` `fdiv` `fsqrt` `fma` `fneg` `fabs` `fcopysign` `fmin` `fmax` `fcmp.<cond>`

- IEEE 754, rounding to nearest even, with subnormals. `fneg`, `fabs` and `fcopysign` only touch the sign bit.
- `fmin` and `fmax` follow IEEE 754-2019 `minimumNumber`/`maximumNumber`: a number wins over a NaN, and -0 is less
  than +0.
- `fcmp` has ordered and unordered conditions, as in LLVM (`oeq`, `olt`, `une`, ...).
- **The bits of a NaN result are the one thing that may differ between targets.** `fcanon` replaces any NaN with the
  canonical one, for guests that define it (RISC-V does).
- Exception flags and other rounding modes cannot be expressed. A guest that needs them calls a helper.
  Exactness is then the helper's, on every host.

## 6. Control flow

| Terminator | Meaning |
|---|---|
| `br ^b(args)` | Go to `^b` |
| `br_if %c, ^a(args), ^b(args)` | Two ways |
| `switch.T %v, [0: ^a, 1: ^b(...)], ^default` | Many ways; compiled as a jump table or as comparisons |
| `ret values` | Return the function's results |
| `tail_call @f(args)` | Leave this frame and continue in `@f`, which has the same results and convention. `@f` may be a [link](#links) |
| `tail_call_indirect @f, %p(args)` | The same, to the address `%p`, where there is a function like `@f` |
| `resume values` | Only in a slow block: go back to where it was entered, with these results |
| `trap` | Control must not get here; stops the way the target's trap instruction does |

The cases of a `switch` ascend, as unsigned numbers, so that checking and compiling need not sort them. In the text a
number may be negative; it then counts as the unsigned one with the same bits, and those come last. The type may be any
integer. A value that no case names goes to the default.

### Guards and exit blocks

Recompiled code is full of rare ways out: the address is outside the window, the instruction is one for the
interpreter, the time slice is used up. As branches, each would end the block, and a single guest load would make three
blocks. So there is one instruction that leaves in the *middle* of a block:

```
guard %ok, ^bail(0x10000040, %a0)      ; go on if %ok, else leave to ^bail with these arguments
```

Its target must be an **exit block**, written `exit ^bail(...)`:

- It ends in `ret`, a tail call or `trap`: an exit block never returns to the function's other blocks.
- It uses only its own parameters, the function's parameters, and constants. Whatever else it needs is passed to it, so
  each `guard` states exactly which values must be alive if it fails.
- It is assumed to be rare and is placed after the hot code. Ordinary branches may go to it too.

This is what makes *precise state* cheap. Guest registers live in SSA values on the hot path and are not written to
memory there. The exit block writes back the ones that have changed. An interrupt or a missing feature sees the exact
guest state at a guest instruction boundary, and the hot path pays only for the comparison.

### Slow blocks: asking the engine

Some work belongs to the **engine** around the generated code: the emulator, simulator or VM. The typical case is a
guest store that turns out to hit a device register (MMIO). The generated code cannot do it, and leaving is not enough
either, because after a load from a device the fragment should go on with the value.

A **slow block** is a detour: it runs in the rare case and *comes back* with a result.

```
%v = load.i32 @mem, %p, le, when %ram, else ^read(0x10000040, %addr)

slow ^read(%pc: i32, %ga: i32) -> i32:
  store.i32 @run, %pc, %ctx + 276, aligned         ; the engine sees where the guest is
  %got, %stop = call @engine_read(%ctx, %ga, 4)
  %go = icmp.eq.i32 %stop, 0
  guard %go, ^stopped                              ; the engine may also end the fragment
  resume %got                                      ; %v is %got
```

If `%ram` is true, this is the plain load. Otherwise the load is **not** performed, `^read` runs, and what it passes to
`resume` becomes the value. There are three ways to a slow block:

| Form | For |
|---|---|
| `load`, `store` or an atomic access with `when %c, else ^slow(args)` | Memory that may be a device, or not mapped, or watched |
| `%x = detour.T %c, %fast, ^slow(args)` | Anything else: `%x` is `%fast` if `%c`, else what the slow block returns |
| `load` or `store` with `on_fault ^slow(args)` | The same without a comparison, by page fault (section 7) |

A slow block obeys the rules of exit blocks (rare, placed after the hot code, sees only its own parameters, the
function's and constants), except that it may end in `resume`. It is entered only in these ways, never by a branch,
and cannot enter another slow block. So the values it needs are listed where it is used, and the hot path does not pay
for them.

What is known when translating needs no detour. An instruction that always goes to the engine (a system register,
"wait for interrupt") is a `call` followed by a `guard`, and so is an access whose address is known to be a device's.

**What the engine may do.** Before the call, the slow block writes the changed guest registers and the guest pc to
memory, so the engine sees the exact state at that instruction. The engine then answers in one of three ways:

1. *Go on.* It has done the access. The fragment resumes with the value.
2. *Stop after it.* It has done the access, but something changed: an interrupt became pending, memory was mapped
   differently, translated code was dropped, a debugger wants control. It finishes the guest instruction in the saved
   state itself (for a load, writes the register), sets the pc of the next one, and the fragment returns at once.
3. *Stop before it.* The access faults. It sets the pc of the guest's exception handler and the fragment returns.

2 and 3 look the same to generated code: a verdict that is not 0, and a pc in memory. Three guarantees make this safe:

- An access is performed **exactly once**, either by the fast path or by the engine. An optimizer never repeats,
  merges or moves an access with a slow block across another one, and never performs the fast access when the
  condition is false.
- The effects of the slow block count as effects of the access. If `@engine_read` declares `writes(@mem)`, because a
  device can do DMA, nothing read from `@mem` before is assumed to be still there after.
- A fragment may be dropped while it is waiting for the engine. Its code stays in place until it has been left:
  releasing code that is running is deferred by the code cache.

An event from *another* thread, such as a timer interrupt, does not call the engine. It sets a flag or clears the
instruction counter, which the fragment looks at with a `volatile` load at its backward branches.

### Links

```
link @next = @not_yet

func @block(%ctx: ptr) -> i32 {
...
  tail_call @next(%ctx)
}
func @not_yet(%ctx: ptr) -> i32 { ^entry: ret 0x10000040 }
```

A **link** is a place that has the address of another fragment. `tail_call @next(...)` goes wherever it leads now, and
`call` can use it, too. It starts out at its *resolver*, an internal function of the same module, which also says what
arguments and results it has, so a link always leads somewhere. The resolver of a recompiler may return the guest
address that is wanted, or call the engine. Once the target has been translated, the frontend calls
`placed_code::try_set_link`, and from then on fragments run into each other without a lookup. Before the target is
dropped, `try_reset_link` brings back the resolver.

Links may be set while the code runs, on this CPU or another. The code reads the link just before it goes there, so it
arrives at the function before or the new one. The one before must stay in place until nothing can be on the way to it.
As with calls by address, whoever sets a link promises that the function there is like the resolver.

A link is a word of data and an indirect jump, which works everywhere. Where the OS backend can change running code, it
could be a patched direct jump instead. That would be faster, and nothing in the IR would change.

### Loops that do not end

microjit does not limit the time that code runs. A frontend that must stay in control (a kernel, a simulator with a time
slice) counts, and guards on the counter at each backward branch, as the example in section 10 does.

## 7. Memory

```
%v = load.i32 @ctx, %ctx + 44, aligned
store.i32 @mem, %v, %p
```

An access names a type, a **region**, an address (`ptr` plus a constant offset), and optional attributes. `i1` cannot
be loaded or stored. `ptradd %p, %i` computes addresses. The index is an integer that is zero-extended, or truncated,
to the size of `ptr`; `ptradd_s` sign-extends it.

| Attribute | Meaning |
|---|---|
| `aligned` | A promise that the address is a multiple of the size. Without it any address works, more slowly on some targets |
| `le` `be` | Byte order of the memory. The default is the machine's own; a recompiler states the guest's |
| `volatile` | Performed exactly once, as written, in order with other volatile accesses: device registers. On 32-bit targets, an `i64` takes two accesses, that at the lower address first |

**Regions** say what cannot overlap. The module declares them (`region @ctx`), and two accesses in different regions
never touch the same bytes. So a store to guest memory does not force the guest registers to be read again, which no
analysis could find out from two pointers. It is a promise by the frontend; a wrong one gives stale values. A region may
be `readonly`: nothing writes it while the code runs.

Or it may be `private`, as the guest registers of one thread are: only the code, and what it calls, uses it while the
code runs. Whatever a function loads or stores there, at a fixed distance from one of its arguments, may then be loaded
and stored at any time while the function runs. With this promise, the optimizer keeps such places in registers during a
loop and stores them where something can see them. Without it, a store that the program would not have done could undo
the store of another thread.

**Atomics** are for memory that other threads use at the same time:

| Operation | Meaning |
|---|---|
| `%v = atomic_load.T @mem, %p + 4, acquire` | `relaxed`, `acquire` or `seq_cst` |
| `atomic_store.T @mem, %v, %p, release` | `relaxed`, `release` or `seq_cst` |
| `%old = atomic_rmw.add.T @mem, %v, %p, seq_cst` | Also `and or xor xchg umin umax smin smax`. Gives what was there before |
| `%old, %done = atomic_cmpxchg.T @mem, %expected, %wanted, %p, acq_rel` | Stores `%wanted` if `%expected` was there. `%done` says so |
| `fence seq_cst` | Only an order, and not `relaxed` |

- The orders are those of C++. `atomic_cmpxchg` has one: if it does not store, it is a load with the part of the order
  that is for loads. It never fails without a reason.
- `T` is `i8` to `i64`, or `ptr`, which can be loaded, stored and exchanged. The address must be a multiple of the size.
- They use the byte order of the machine. For the other one, `bswap` goes around an exchange, a load or a store, and an
  addition is a loop with `atomic_cmpxchg`.
- Like other accesses, they may have a slow block: `..., relaxed, when %c, else ^slow(...)`. The one of `atomic_cmpxchg`
  returns two values.
- The optimizer never removes or joins them, and forgets what it knows of all regions but `readonly` and `private` ones.
- None takes a lock. A target that cannot do a size without refuses it: `i64` with 32-bit registers, and all of them on
  a RISC-V CPU without the extension A.
- Load-reserved/store-conditional has no equivalent; a guest's is done by a helper or with `atomic_cmpxchg`.

A compiled loop of load-reserved and store-conditional takes registers that other functions keep values in, but only in
functions that have one. AArch64 needs no loops if `aarch64_options::lse` says that the CPU has the atomics of Armv8.1.

**Stack**: `%s = stack_slot 24, align 8` gives the address of a fixed-size, aligned area in the function's frame, for
instance for results that helpers return through memory. It belongs in the entry block, so there is one area for each
call, however often blocks run. The memory is there until the function returns or leaves by a tail call, which must not
pass the address on; what it contains at first is not defined. Accesses to it name a region like all others. The
alignment is at most 16, on Cortex-M 8, as the stack has no more there. There is no dynamic allocation. A compile option
limits the frame size, and a function that exceeds it is refused, because kernel stacks are small.

**Page faults**: a frontend may let the MMU find device and bad addresses instead of comparing, by leaving those pages
unmapped. A host fault at the access then has to continue in a slow or exit block:
`load.i32 @mem, %p, on_fault ^read(...)`. This makes plain memory free of checks and devices very slow. It needs an
optional OS backend operation that reports faults, and is not in the first version.

## 8. Functions and calls

```
external @float_op(ptr, i32, i32, i32) -> i32  reads(@ctx) writes(@ctx)

%failed = call @float_op(%ctx, 17, 0x00030201, 7)
```

- **Externals** are host functions with the platform's C calling convention. They must not throw. The host supplies
  their addresses by name or index when the code is placed; the IR never contains one.
- **Effects** say what an external may touch: `reads(...)`, `writes(...)`, or `pure`. Without them it may read and write
  every region. They decide which guest registers have to be in memory around the call. `pure` promises more: only the
  arguments decide the results, and nothing else happens. Such a call may be left out or shared; any other is always
  made, even if it writes no region.
- **Conventions**: `host` for functions that C++ calls (results as the C ABI returns them in registers, at most two
  integers), and `internal` (default) for calls between generated functions, with up to eight results in registers.
  `tail_call` needs both ends to be `internal`. A `host` function that calls an `internal` one is the way in.
- `call_indirect @f, %p(args)` calls the address `%p` in the way that `@f` is called: with its signature, convention and
  effects. `@f` is an internal function, for the address of another one like it, or an external, for functions that C++
  can call. An external that is only used like this describes a type of function, and needs no address when the code is
  placed. Whatever is called must keep to all of this; generated code does not check it. `placed_code::address` has the
  address of a function. The reference interpreter is told the addresses with `set_addresses`, and stops with an error
  if there is no such function at one.
- An interpreter can therefore be written as one function for each operation, with a table of their addresses. Each ends
  with a `tail_call_indirect` to the next, so there is no loop, and the stack does not grow.
- On hardware that has them, functions reachable by address have to start with a landing pad (`endbr64`, `bti c`). The
  code generators do not write these yet.

**Source positions**: `src N` attaches an opaque 32-bit number to the instructions after it, such as a guest pc or a
bytecode offset. The finished code comes with a table from code offset to position, for profilers, crash reports and
debuggers.

## 9. Building it

A module can be built in two ways: by C++ calls, for frontends that translate, and from text, for everything that is
written by a person or comes from another program. Both make the same `ir::module`, go through the same verifier and can
express the same things. The C++ names below are illustrative.

### From C++

`ir::builder` appends to a function and checks types as it goes.

```cpp
// All memory comes from the caller: an arena that is reset after each translation.
ir::module module = RELOCO_TRY(ir::module::try_create(arena.ref(), ir::profiles::embedded_1));
ir::region ctx = RELOCO_TRY(module.try_add_region("ctx"));
ir::builder build(module, RELOCO_TRY(module.try_add_function("next", parameters, results)));

ir::value a = build.load(ir::type::i32, {ctx, build.parameter(0), 44, ir::attribute::aligned});
ir::value one = build.constant(ir::type::i32, 1);
ir::value next = build.integer(ir::int_op::add, a, one);
build.ret({next});
auto done = build.finish();                     // expected<void, ir::problem>
```

Every call can fail, for lack of memory or because of a mistake. To keep frontends readable, none of them returns an
error. The builder remembers the first one, operations after it do nothing, and `finish()` returns it, or what the
verifier finds.

### From text

```cpp
reloco::string_view text = R"(
  profile embedded.1
  func host @add3(%a: i32, %b: i32, %c: i32) -> i32 {
  ^entry:
    %s = add.i32 %a, %b
    %t = add.i32 %s, %c
    ret %t
  }
)";

auto module = ir::parse(text, arena.ref());     // expected<ir::module, ir::parse_error>
if (!module) {
  log("{}", module.error());                    // for example "5:10: unknown operation"
}
```

The parser is part of the library, not a test tool: it is header-only, allocates only from the given allocator, does
not recurse, and can run in a kernel. It is a header of its own, `microjit/ir/text.hpp`, so a frontend that only uses
the builder does not pay for it. Uses include kernels written by hand, code kept in files or sent by another program,
and bug reports that can be run again.

The two can be mixed. Text may be added to a module that C++ has started, for example a hand-written fast path that
generated functions call by name, and `module.find("add3")` gives C++ access to what the text defined. Externals are
bound by name either way.

Text may be hostile. A wrong text gives an error with its line and column, never an assertion, and the limits of section
13 apply. A text that parses is still only trusted as far as section 2 says: it can access any memory it computes an
address for.

### Variables, so that a frontend does not have to do SSA

Working out block parameters by hand is tedious. The builder offers mutable **variables**, and turns them into SSA while
it appends (Braun et al., *Simple and Efficient Construction of Static Single Assignment Form*):

```cpp
const ir::variable sum = build.declare(ir::type::i32);
build.set(sum, build.constant(ir::type::i32, 0));
...
const ir::value before = build.get(sum);        // in any block; parameters appear where they are needed
build.set(sum, build.integer(ir::int_op::add, before, x));
```

`get` gives what was set last on the way to where the builder appends now. Blocks may be filled in any order, a bit here
and a bit there, and nobody has to say when all the ways to a block are known: `finish` works that out. It adds a
parameter only to a block where different values meet, and to exit and slow blocks, which can only use what they are
given. A guard passes the values that hold where it is. A slow block has variables of its own from there on; only its
result comes back.

If there is a way to a `get` on which nothing was set, `finish` says so, and names the block with the `get`. In a block
that nothing leads to, variables that are not set there are 0.

A variable can have a **home** in memory, such as a guest register in the context:

```cpp
const ir::address at{ctx, state, 40, ir::attribute::aligned};           // x10 of the register file
const ir::variable a0 = build.declare_home(ir::type::i32, at);
```

It behaves as if `get` were a load from there and `set` a store. But it is kept in a value for as long as nothing can
see the difference:

- It is loaded when it is needed and may not be known: before a loop rather than in it, and in an exit or slow block if
  only that needs it.
- If it may have been set, it is stored before a call whose effects include reading or writing its region, before a load
  or store in the region that may touch it, and before the function ends, with `ret`, `tail_call` or `trap`. So an exit
  block writes back all that has changed on some way there, without the frontend doing anything for it.
- After a call that may write the region, or a store there, it is loaded again if it is needed.
- A slow block may set it, and call what writes it. The code that enters such a block stores it before, and loads it
  again after that. An engine function that only needs a part of the context should have a region of its own for that.

So a recompiler can be written as simply as an interpreter, one guest instruction at a time with `get` and `set`, and
still gets registers instead of memory traffic, with precise exits. Homes exist only in the builder. The IR contains
plain loads, stores and exit blocks.

The region has to be `private`, since a home may be loaded or stored at other times than the program says. The base is
an argument of the function or a constant, and the same for all homes of a region, so that it is known that they do not
overlap. A function can have 256.

What follows is not there yet. Slow paths could work the same way. The frontend would say what is plain memory and which
engine functions do the rest, once, and every guest access goes through it:

```cpp
ir::guest_memory memory{mem, base_pointer, engine_read, engine_write};
...
ir::value v = build.guest_load(memory, ir::type::i32, address, is_ram);   // slow block, homes and verdict included
```

### One description for the interpreter and the compiler

Frontends usually start from an interpreter. If the handlers are written against an interface instead of `+` and `<<`,
one source serves both:

```cpp
template <class Ops> void execute_addw(Ops &ops, const instruction &in) {
  ops.set(in.rd, ops.add(ops.get(in.rs1), ops.get(in.rs2)));
}

execute_addw(evaluator, in);   // does it now, on numbers
execute_addw(translator, in);  // appends the IR for it
```

microjit provides the first half: `ir::eval`, the operations of section 5 on concrete values with the same results. The
constant folder and the reference interpreter (section 12) use it too, so there is a single definition of what `sdiv`
means. A handler written this way cannot use a C++ `if` on a guest value, which has no value yet when translating; it
uses `select`, `guard` or branches.

## 10. Example: a recompiled RV32 loop

Guest code at `0x10000040`, which increments a word until it reaches `a2`:

```
10000040  lw   a0, 4(a1)
10000044  addi a0, a0, 1
10000048  sw   a0, 4(a1)
1000004c  bne  a0, a2, 0x10000040
```

Guest memory is a 64 KiB window at `0x10000000`. `%map` has one byte per 256 bytes of the window that is not 0 where
translated code came from. The context holds x0 to x31 from offset 0, and the instructions left in the time slice at
offset 272.

```
profile embedded.1

region @ctx                     ; the register file
region @mem                     ; the guest's memory
region @map                     ; which guest memory has been translated

; Results: the next guest pc, and why it stopped
;   (0: go on there, 1: interpret that instruction, 2: translated code was overwritten).
func @rv32_10000040(%ctx: ptr, %mem: ptr, %map: ptr) -> (i32, i32) {
^entry:
  %a0.0  = load.i32 @ctx, %ctx + 40, aligned         ; x10
  %a1    = load.i32 @ctx, %ctx + 44, aligned         ; x11
  %a2    = load.i32 @ctx, %ctx + 48, aligned         ; x12
  %n.0   = load.i32 @ctx, %ctx + 272, aligned
  br ^loop(%a0.0, %n.0)

^loop(%a0: i32, %n: i32):
  src 0x10000040                                     ; lw a0, 4(a1)
  %off   = add.i32 %a1, 0xf0000004                   ; a1 + 4 - 0x10000000
  %in    = icmp.ule.i32 %off, 0xfffc
  guard %in, ^leave(0x10000040, 1, %a0, %n)
  %low   = and.i32 %off, 3
  %even  = icmp.eq.i32 %low, 0
  guard %even, ^leave(0x10000040, 1, %a0, %n)
  %p     = ptradd %mem, %off
  %old   = load.i32 @mem, %p, aligned, le
  src 0x10000044                                     ; addi a0, a0, 1
  %new   = add.i32 %old, 1
  src 0x10000048                                     ; sw a0, 4(a1): same address, already checked
  store.i32 @mem, %new, %p, aligned, le
  %page  = lshr.i32 %off, 8
  %flag  = ptradd %map, %page
  %code  = load.i8 @map, %flag
  %clean = icmp.eq.i8 %code, 0
  %n3    = sub.i32 %n, 3
  guard %clean, ^leave(0x1000004c, 2, %new, %n3)     ; the store is done, so go on after it
  src 0x1000004c                                     ; bne a0, a2, 0x10000040
  %n4    = sub.i32 %n, 4
  %more  = icmp.ne.i32 %new, %a2
  br_if %more, ^again, ^leave(0x10000050, 0, %new, %n4)

^again:                                              ; the backward branch: is there time left?
  %time  = icmp.sgt.i32 %n4, 0
  br_if %time, ^loop(%new, %n4), ^leave(0x10000040, 0, %new, %n4)

exit ^leave(%pc: i32, %why: i32, %a0.x: i32, %n.x: i32):
  store.i32 @ctx, %a0.x, %ctx + 40, aligned          ; the only register that has changed
  store.i32 @ctx, %n.x, %ctx + 272, aligned
  ret %pc, %why
}
```

What to notice:

- One iteration has one guest load, one guest store and one look at the code map. The guest registers stay in host
  registers; today's engine loads and stores them around every instruction.
- A failing check at the first `lw` leaves with the `a0` of the *previous* iteration, which is what the guest would see.
  That is why `%a0` is a parameter of the loop although the loop overwrites it.
- `%off` does not change in the loop, so the optimizer moves both address checks out of it. The regions tell it that
  the store to `@mem` does not change `@map` or `@ctx`.
- With builder variables that have a home, the frontend writes none of the block parameters or the stores in `^leave`
  itself.

### A device register

The same kind of code, `lw a0, 0(a1)`, `addi a0, a0, 1`, `sw a0, 0(a1)`, where `a1` may point to RAM or to a device.
Everything outside the window goes to the engine, which also decides about bad addresses. The look at the code map is
left out. `@run` is the part of the context through which the two sides talk: the pc at offset 276. It is a region of
its own, so that the engine writing it does not mean that it changes registers.

```
profile embedded.1

region @ctx
region @mem
region @run
external @engine_read(ptr, i32, i32) -> (i32, i32)     reads(@ctx, @run) writes(@run, @mem)  ; value, verdict
external @engine_write(ptr, i32, i32, i32) -> i32      reads(@ctx, @run) writes(@run, @mem)  ; verdict

func @rv32_device(%ctx: ptr, %mem: ptr) -> (i32, i32) {
^entry:
  %a1  = load.i32 @ctx, %ctx + 44, aligned
  %off = sub.i32 %a1, 0x10000000
  %ram = icmp.ule.i32 %off, 0xfffc
  %p   = ptradd %mem, %off
  src 0x10000040                                     ; lw a0, 0(a1)
  %old = load.i32 @mem, %p, le, when %ram, else ^read(0x10000040, %a1)
  src 0x10000044                                     ; addi a0, a0, 1
  %new = add.i32 %old, 1
  src 0x10000048                                     ; sw a0, 0(a1)
  store.i32 @mem, %new, %p, le, when %ram, else ^write(0x10000048, %a1, %new)
  br ^leave(0x1000004c, 0, %new)

slow ^read(%pc.r: i32, %at.r: i32) -> i32:           ; no register has changed yet
  store.i32 @run, %pc.r, %ctx + 276, aligned
  %got, %stop.r = call @engine_read(%ctx, %at.r, 4)
  %go.r = icmp.eq.i32 %stop.r, 0
  guard %go.r, ^stopped
  resume %got

slow ^write(%pc.w: i32, %at.w: i32, %a0.w: i32):     ; a0 has
  store.i32 @ctx, %a0.w, %ctx + 40, aligned
  store.i32 @run, %pc.w, %ctx + 276, aligned
  %stop.w = call @engine_write(%ctx, %at.w, %a0.w, 4)
  %go.w = icmp.eq.i32 %stop.w, 0
  guard %go.w, ^stopped
  resume

exit ^stopped:                                       ; the engine has set the state and the pc
  %next = load.i32 @run, %ctx + 276, aligned
  ret %next, 3

exit ^leave(%pc: i32, %why: i32, %a0.x: i32):
  store.i32 @ctx, %a0.x, %ctx + 40, aligned
  ret %pc, %why
}
```

In RAM this is one comparison, two branches that are not taken, a load, an add and a store. A 64-bit value and a verdict
do not fit into the two result registers of a 32-bit host; there the engine returns the value through a `stack_slot`.

## 11. The text format

The notation of the examples is the text format (`.mjir` files). It is an input like the C++ builder, and what the
printer writes. Each file starts with its profile, which also fixes the meaning and spelling of its operations, so later
versions of microjit keep reading it.

```
module    = "profile" name "." integer { "+" name } { region | external | link | function }
region    = "region" "@" name [ "readonly" | "private" ]
external  = "external" "@" name "(" [ types ] ")" [ "->" results ] { effect }
link      = "link" "@" name "=" "@" name
effect    = "pure" | ( "reads" | "writes" ) "(" "@" name { "," "@" name } ")"
function  = "func" [ "host" ] "@" name "(" [ params ] ")" [ "->" results ] "{" { block } "}"
results   = type | "(" types ")"
types     = type { "," type }
params    = "%" name ":" type { "," "%" name ":" type }
block     = [ "exit" | "slow" ] "^" name [ "(" params ")" ] [ "->" results ] ":" { instr }
instr     = [ "%" name { "," "%" name } "=" ] opcode { "." suffix } [ operand { "," operand } ]
          | "src" integer
          | "switch" "." type "%" name "," "[" [ case { "," case } ] "]" "," target
          | "%" name "=" "stack_slot" integer "," "align" integer
case      = integer ":" target
target    = "^" name [ "(" operands ")" ]
operands  = operand { "," operand }
operand   = "%" name [ "+" integer ] | [ type ] integer | "sym" "@" name | "@" name [ "(" operands ")" ] | target
          | attribute
          | "when" operand | "else" operand | "on_fault" operand
comment   = ";" to the end of the line
```

- Integers are decimal or hexadecimal, and may be negative. Float constants are written as their bits (`0x3f800000`), so
  that no text has two readings and the parser needs no floating point. A constant takes its type from its position.
  Where that does not tell (the operand of `zext`, `sext`, `trunc` and `inttoptr`, the index of `ptradd`), the type is
  written in front: `zext.i64 i8 255`.
- Blocks, functions and externals may be used before they are defined. A value must be defined earlier in the text, so
  that one pass is enough. The printer orders blocks accordingly.
- Names consist of letters, digits, `_`, `.` and `$`. Those of values and blocks belong to the text: the IR in memory
  has numbers, and the printer writes `%12` and `^3`.
- **Printing and parsing again gives the same module**, and printing that gives the same text. The tests check this with
  the examples of this document and with thousands of randomly changed texts.

The printer writes to any `microfmt::sink`, so it works in a kernel log. The parser is built on microfmt's
`token_stream`.

## 12. Checking

**The verifier** checks a function before it is compiled: types and operand counts, one terminator per block,
definitions that dominate their uses, branch arguments that match, the rules for exit and slow blocks, and the profile.
It reports the first problem as the instruction's number and a message, as `reloco::bpf_verifier` does. It allocates
only from the caller's allocator and does not recurse, so deep control flow cannot overflow a kernel stack. A block
that nothing leads to is allowed. It is checked as if the entry led to it. IR that verifies never makes the compiler
assert or loop, whatever produced it. It says nothing about whether memory accesses are right (principle 3).

**The reference interpreter** runs verified IR directly on `ir::eval`. It has three uses:

- it is the oracle for tests: random functions run on it and on each backend and must agree, except for NaN bits;
- it runs where memory cannot be made executable, so a frontend needs no separate fallback;
- it lets a frontend be debugged without a code generator in the picture.

It is `ir::interpreter` (`interpreter.hpp`). Externals are calls of a function that the host gives it. Calls do not
recurse on the host's stack, and a limit on the number of instructions ends programs that do not end by themselves.

## 13. In memory

Sizes matter on small targets, and building must be fast. So there are arrays and 32-bit indices, not objects and
pointers:

| Array | Entry |
|---|---|
| instructions | 24 bytes: opcode, type, attributes, where its operands and results are, its block, and the next one in it |
| values | 8 bytes: type, and the instruction or block that defines it |
| operand list | 4 bytes each: values, blocks, offsets |
| blocks | 24 bytes: first and last instruction, types and values of the parameters, kind |
| constants | 8 bytes; one that was used shortly before is used again |

That is about 45 bytes per instruction, or 1.5 KiB for the first example above. Handles (`ir::value`, `ir::block`)
are typed indices, are copied freely, and stay valid while the arrays grow. Limits on instructions, blocks and code
size are compile options, so untrusted input cannot use up a kernel's memory. A function's memory can be reused as
soon as its code exists.

### From IR to running code

```
frontend -> builder -> verifier -> optimizer (optional) -> code generator -> placement
                                                                             (os::os_backend_traits)
```

The target is a run-time value (`arch::arch_id`), so the code generator for one CPU can be tested on another. Each
one is a header of its own and a program contains only those it includes. Only placement needs the system, through the
OS backend contract (`microjit/os/backend.hpp`): executable memory, making it writable for a moment, and synchronizing
instruction caches.

**The optimizer** knows no target. It folds constants, computes nothing twice, forwards what was loaded or stored to
later loads, and drops stores that are overwritten unseen, decided branches, dead code, and block parameters that are
always the same. A frontend may therefore load and store guest registers around every guest instruction, and within a
stretch of code without calls and guards most of that disappears. It keeps to the guarantees above: volatile accesses,
accesses with a slow block and calls that are not `pure` are made as often as written and in that order, and a guard,
slow block or call finds in memory what it may read. A load that is not volatile may be left out, so its fault cannot
be counted on.

In loops, it does first what gives the same each time around: operations, and those loads and guards that every
iteration starts with. It also keeps the cells of `private` regions in values. A frontend may translate one guest
instruction after the other, each with its loads and stores of guest registers, and the loop still has them in host
registers. They are stored on the ways out, and at the start of slow blocks and of the exit blocks of guards, which are
copied for that. A call in the loop that may use the region prevents this, so externals should declare their effects.

**Code generators** know their target, but do not change the IR. Before registers are assigned, an analysis that they
share (`codegen/selection.hpp`) marks the operations that the instruction using them can do as well. These get no code
and no register. A target describes what its instructions can do; on x86-64 that is `base + index * 8 + offset` in
loads and stores, sums with a shifted operand, comparing for whatever has a condition, and comparing with memory. So a
frontend should write addresses as `shl` by a constant and `ptradd` in the block of the access, and comparisons in the
block of the branch. A load is only done later if nothing in between may write to memory.

For targets with 32-bit registers, `ir/lower_long.hpp` first replaces each `i64` by two `i32`, with `add_carry` and
`sub_borrow` between the halves. Division becomes a call of a function in the IR that is added to the module, so there
is nothing to link. Everything after that only sees values that fit a register. On Cortex-M the carry between the halves
stays in the CPU's flags, so a sum of `i64` is two instructions, and a comparison with a branch three or five.

A `switch` (`codegen/switching.hpp`) is compiled by halves: it compares with the number in the middle until at most three
cases are left, or until the rest is close enough together for a table of up to 256 entries. An entry is a jump
instruction rather than an address, so there is nothing to relocate and no data to load. If the table covers all numbers
of the type, as with 256 opcodes of an `i8`, nothing is compared at all.

The generators for load/store architectures share a base class (`codegen/generator.hpp`), which knows where values are
and does everything about control: moves that happen at once, branches, exits, and slow blocks. A target adds its
instructions, its frame and its calling convention.

RISC-V branches reach 4 KiB. The generator first assumes that this is enough, and only if it was not, it generates the
module again with branches that reach 1 MiB. Its options say which extensions the CPU has; without them it needs no more
than I and M. One generator serves both sizes of registers. With 32 bits it needs the module from before `i64` became
pairs as well, because the calling convention treats an `i64` on the stack or in a struct differently from two `i32`.

Registers are then assigned in one pass over the function. If it is free, a value gets the register of the block
parameter it is passed to, or the one in which it arrives or a call takes it, which saves moves.

Done so far: the IR with its builder, verifier, printer, parser and reference interpreter; the optimizer; the
generators for x86-64, AArch64, RISC-V (64 and 32 bits) and Thumb-2 (Cortex-M) with their instruction selection; and
backends for Linux and for systems without an MMU. The proposed order of the rest: the missing parts of the IR, then the
other 32-bit targets.

## 14. Decisions

Decided:

1. **Block parameters rather than phi.**
2. **RISC-V results for division.** AArch64 returns 0 for division by zero, and x86 traps; one rule had to be chosen,
   and this one leaves nothing undefined.
3. **Cortex-M comes early.** It is a target of its own, `arch_id::thumb`, since it needs Thumb-2, a different encoder
   from A32 (`arch_id::arm`, Armv7-A). It means Armv7-M and later; Armv6-M (Cortex-M0) has too little of Thumb-2.
4. **Profiles like RVA23**, with floating point only in the application profile.

Open, with a recommendation that the text above assumes:

5. **When vectors are needed.** Leaving `v128` out keeps the first version small, but guest vector code would have to go
   through helpers.
6. **The engine's answers.** Slow blocks let the engine go on, or stop with the state it has left in memory. The
   alternative, always leaving the fragment for MMIO and entering it again, needs no new construct, but costs every
   device access a dispatch, and splits each fragment at every access that might be one.
7. **The contents of the profiles.** That there are profiles like RVA23 is decided. Open is whether three are the right
   number, and what is optional in each. Once published, a profile is frozen, so this has to be right before the first
   release, though not before the first code.
8. **C++17.** The same minimum as reloco, microfmt and structo, so that microjit can be embedded wherever they are.
   microlinker requires C++20.
