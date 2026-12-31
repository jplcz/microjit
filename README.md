<!--
SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>

SPDX-License-Identifier: BSD-2-Clause
-->

# jplcz_microjit

`microjit` is a small, header-only C++17 library that generates machine code at run time, for several CPU
architectures. A program describes what it wants in a typed SSA form, similar to LLVM IR but much
smaller, from C++ or as text, and gets native code back. It is meant for interpreters that compile their hot code and
for recompilers that run code of another CPU.

It is built on [`jplcz_reloco`](https://github.com/jplcz/reloco) and
[`jplcz_microfmt`](https://github.com/jplcz/microfmt), and made for the same places: kernels, firmware and ordinary
programs. It allocates only from an allocator you give it, throws nothing, and reaches the operating system only through
a backend that you can write yourself.

> **Status: early.** IR can be built from C++ or read from text, checked, interpreted, optimized, and compiled for
> x86-64 with the System V calling convention, for AArch64, for RISC-V with 64 and 32 bits, and for Cortex-M from
> Armv7-M on. All but the code for x86-64 has only run in an emulator so far. There are backends for Linux programs and
> for firmware. Other architectures, floating point and atomics are still missing.

| Document | Covers |
|---|---|
| [The microjit IR](docs/ir-design.md) | The input: types, operations and what they mean, profiles, side exits, calls to the engine (MMIO), C++ and text input, worked examples |

## Using it

As with reloco and microfmt, a project embeds microjit from CMake:

```cmake
include(FetchContent)
FetchContent_Declare(jplcz_microjit GIT_REPOSITORY https://github.com/jplcz/microjit.git GIT_TAG master)
FetchContent_MakeAvailable(jplcz_microjit)   # or add_subdirectory(third_party/microjit)

target_link_libraries(my_target PRIVATE jplcz_microjit::microjit)
```

An embedded microjit adds only its targets: no tests, warnings, install rules or changes to your settings.

It takes reloco and microfmt from, in this order: targets your project already has; a local checkout named by
`JPLCZ_MICROJIT_RELOCO_SOURCE_DIR` and `JPLCZ_MICROJIT_MICROFMT_SOURCE_DIR` (CMake or environment variables); GitHub, at
`JPLCZ_MICROJIT_<NAME>_GIT_REPOSITORY` and `_GIT_TAG`. With `JPLCZ_MICROJIT_USE_INSTALLED_DEPENDENCIES=ON` it uses
`find_package` instead.

microjit has no settings of its own for assertions or default allocators. It uses reloco's, so a kernel configures them
once, with `JPLCZ_RELOCO_PORTING_HEADERS`.

### As a shared library

By default every program and library that uses microjit contains its own copy of the code. Several of them can share one
instead, as with `RELOCO_SHARED`:

- `JPLCZ_MICROJIT_BUILD_SHARED=ON` builds `libmicrojit.so`. Link to `jplcz_microjit::microjit-so` instead of
  `jplcz_microjit::microjit`; the source stays the same.
- To put microjit into a library of your own, link that library to `jplcz_microjit::microjit-shared-export`, include
  `<microjit/microjit_compile.hpp>` in one of its files, and link its users to `jplcz_microjit::microjit-shared`.

Every part of a program must make the same choice. reloco and microfmt stay header-only unless you also link their
`-shared` targets.

## Porting it to a system

Generated code needs executable memory, and how to get it differs between systems. A port specializes
`microjit::os::os_backend_traits<Tag>` (`microjit/os/backend.hpp`):

| Operation | Purpose |
|---|---|
| `page_size` | Granularity of code memory |
| `try_allocate_code` / `release_code` | Executable memory |
| `try_open_code` / `close_code` | Make pages writable for a moment, possibly at another address |
| `try_synchronize_code` | Make every CPU see the new instructions |

Memory that is mapped twice, memory whose protection changes, and a microcontroller without an MMU all fit.
`microjit/os/backend_archetype.hpp` is a template to copy, and `tests/test_os_backend.cpp` contains the smallest
port. `static_assert(microjit::os::is_os_backend_v<my_tag>)` tells whether a port is complete.

Two backends exist: `microjit/os/linux.hpp` for Linux programs, and `microjit/os/flat_memory.hpp` for systems without an
MMU, which puts code into a range of RAM that you set aside. `tests/firmware/` is a complete example of the latter: a
program for a Cortex-M or a RISC-V CPU with 32 bits that compiles IR and runs it, with nothing below it.

## Development

```sh
export JPLCZ_MICROJIT_RELOCO_SOURCE_DIR=$PWD/../reloco      # optional: local checkouts instead of GitHub
export JPLCZ_MICROJIT_MICROFMT_SOURCE_DIR=$PWD/../microfmt

cmake --preset gcc && cmake --build --preset gcc && ctest --preset gcc
```

Other presets are `clang`, `cross-aarch64`, `cross-arm`, `cross-riscv64` and `cross-i686` (tests under qemu-user), and
`tidy`, which needs `RELOCO_TIDY_PLUGIN`. All code, tests included, has to pass reloco-tidy without findings.

- A function that is not a template is declared `MICROJIT_API` in a `.hpp`, and its body goes into an `.ipp` next to it,
  as in reloco (`microjit/arch/arch.hpp` is an example). A new header is also added to `microjit_compile.hpp`.
- The code follows reloco's
  [safety coding standards](https://github.com/jplcz/reloco/blob/master/CODING_STANDARDS.md).
- The build compiles each header alone as C++17, 20 and 23, runs the tests both header-only and against the shared
  library, and links everything without a C library. That last check allows only `memcpy`, `memmove`, `memset`,
  `memcmp`, `memchr` (for the text format) and `strlen`, which a kernel has to provide, besides what reloco asks of a
  port and the 32-bit division helpers of the Arm ABI.

## License

BSD-2-Clause. See [LICENSE](LICENSE).
