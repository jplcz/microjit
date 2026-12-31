// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/* The start and the timer of a Cortex-M, and what Arm's compilers call. */

#include "startup.h"

uint32_t firmware_semihosting(uint32_t operation, const void *argument) {
  register uint32_t r0 __asm__("r0") = operation;
  register const void *r1 __asm__("r1") = argument;
  __asm__ volatile("bkpt 0xAB" : "+r"(r0) : "r"(r1) : "memory", "cc");
  return r0;
}
/* Arm's names for the same, some of which take their arguments in another order. */
#define ARM_NAMES(suffix)                                                                                              \
  void __aeabi_memcpy##suffix(void *to, const void *from, size_t size) { firmware_copy(to, from, size); }              \
  void __aeabi_memmove##suffix(void *to, const void *from, size_t size) { firmware_copy(to, from, size); }             \
  void __aeabi_memset##suffix(void *to, size_t size, int value) { firmware_fill(to, size, value); }                    \
  void __aeabi_memclr##suffix(void *to, size_t size) { firmware_fill(to, size, 0); }
ARM_NAMES()
ARM_NAMES(4)
ARM_NAMES(8)

/* The quotient in r0 and r1, and the remainder in r2 and r3. */
#define DIVISION(name, function)                                                                                       \
  __attribute__((naked)) void name(void) {                                                                             \
    __asm__("push {lr}\n sub sp, #12\n mov r12, sp\n str r12, [sp, #-8]!\n bl " #function                              \
            "\n ldrd r2, r3, [sp, #8]\n add sp, #20\n pop {pc}");                                                      \
  }
DIVISION(__aeabi_uldivmod, firmware_divide)
DIVISION(__aeabi_ldivmod, firmware_divide_signed)

/* --- Start and interrupts --- */

static volatile uint32_t *hardware(uintptr_t at) { return (volatile uint32_t *)at; }

__attribute__((used)) void firmware_timer(const uint32_t *pushed) { firmware_interrupted(pushed[6]); }
__attribute__((naked)) static void timer(void) { __asm__("mov r0, sp\n b firmware_timer"); }
static void fault(void) { firmware_fail("a fault, with CFSR", *hardware(0xE000ED28U)); }

_Noreturn void reset(void) {
  firmware_copy(data_start, data_source, (size_t)(data_end - data_start));
  firmware_fill(bss_start, (size_t)(bss_end - bss_start), 0);
  *hardware(0xE000ED14U) |= 1U << 4U; /* CCR: fault on division by 0 */
  *hardware(0xE000E014U) = 1999;      /* SysTick */
  *hardware(0xE000E018U) = 0;
  *hardware(0xE000E010U) = 7;
  firmware_run();
}

typedef void (*handler)(void);
__attribute__((section(".vectors"), used)) static const handler vectors[16] = {
    (handler)stack_end, reset, fault, fault, fault, fault, fault, 0, 0, 0, 0, fault, 0, 0, fault, timer};
