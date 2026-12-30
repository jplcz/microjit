// SPDX-FileCopyrightText: 2026 Jarosław Pelczar <jarek@jpelczar.com>
//
// SPDX-License-Identifier: BSD-2-Clause

// Everything microjit may ask of the environment it is linked into: the functions that compilers call on their own, and
// the panic function of the environment's reloco configuration. Linked, never run, so the bodies do not matter. If this
// link fails with an undefined symbol, microjit has started to use a library that a kernel does not have.

#include <microjit/microjit_compile.hpp>

#include <cstddef>

extern "C" {
void *memcpy(void *to, const void *, std::size_t) noexcept { return to; }
void *memmove(void *to, const void *, std::size_t) noexcept { return to; }
void *memset(void *to, int, std::size_t) noexcept { return to; }
int memcmp(const void *, const void *, std::size_t) noexcept { return 0; }
std::size_t strlen(const char *) noexcept { return 0; }

#if defined(__arm__)
// Armv7-A may lack a divide instruction, so 32-bit division calls `__aeabi_uidiv`, which every Arm kernel has. libgcc's
// one, used here, reports a division by 0 with this. microjit never divides by 0.
int raise(int) noexcept { return 0; }
#endif

[[noreturn]] void microjit_test_panic(const char *, const char *, int, const char *) noexcept { __builtin_trap(); }
}
