// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// Everything microjit may ask of the environment it is linked into: the functions that compilers call on their own, and
// the panic function of the environment's reloco configuration. Linked, never run, so the bodies do not matter. If this
// link fails with an undefined symbol, microjit has started to use a library that a kernel does not have.

#include <microjit/microjit_compile.hpp>

#include <reloco/default_allocator.hpp>

#include <cstddef>

// reloco's containers name this hook even if they are given an allocator, as microjit always does.
reloco::allocator_ref reloco::reloco_global_alloc::default_allocator() noexcept { __builtin_trap(); }

#define PORT RELOCO_UNSAFE_ATTR("the only definition in this library, which has no C library")

extern "C" {
PORT void *memcpy(void *to, const void *, std::size_t) noexcept { return to; }
PORT void *memmove(void *to, const void *, std::size_t) noexcept { return to; }
PORT void *memset(void *to, int, std::size_t) noexcept { return to; }
PORT int memcmp(const void *, const void *, std::size_t) noexcept { return 0; }
// Only the text format needs `memchr`, for the lexer. C libraries declare it for C++ in different ways, so this has a
// name of its own, and only the symbol is `memchr`.
const void *microjit_test_memchr(const void *, int, std::size_t) noexcept __asm__("memchr");
PORT const void *microjit_test_memchr(const void *, int, std::size_t) noexcept { return nullptr; }
PORT std::size_t strlen(const char *) noexcept { return 0; }

#if defined(__arm__)
// Armv7-A may lack a divide instruction, so 32-bit division calls `__aeabi_uidiv`, which every Arm kernel has. libgcc's
// one, used here, reports a division by 0 with this. microjit never divides by 0.
PORT int raise(int) noexcept { return 0; }
#endif

[[noreturn]] PORT void microjit_test_panic(const char *, const char *, int, const char *) noexcept { __builtin_trap(); }
}
