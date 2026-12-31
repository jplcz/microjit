// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/* The start and the timer of a RISC-V CPU with 32 bits, in machine mode, on the `virt` board that QEMU emulates, and
 * what compilers call for 64-bit numbers. */

#include "startup.h"

__attribute__((naked, noinline)) uint32_t firmware_semihosting(uint32_t operation, const void *argument) {
  /* The instructions around `ebreak` tell that it is for the debugger. They have to be of 4 bytes, and on one page. */
  __asm__(".balign 16\n slli x0, x0, 0x1f\n ebreak\n srai x0, x0, 7\n ret");
}

/* --- The functions that compilers call --- */

uint64_t __udivdi3(uint64_t a, uint64_t b) {
  uint64_t rest = 0;
  return firmware_divide(a, b, &rest);
}
uint64_t __umoddi3(uint64_t a, uint64_t b) {
  uint64_t rest = 0;
  firmware_divide(a, b, &rest);
  return rest;
}
int64_t __divdi3(int64_t a, int64_t b) {
  uint64_t rest = 0;
  return (int64_t)firmware_divide_signed((uint64_t)a, (uint64_t)b, &rest);
}
int64_t __moddi3(int64_t a, int64_t b) {
  uint64_t rest = 0;
  firmware_divide_signed((uint64_t)a, (uint64_t)b, &rest);
  return (int64_t)rest;
}

/* --- Start and interrupts --- */

static volatile uint32_t *hardware(uintptr_t at) { return (volatile uint32_t *)at; }

static void next_interrupt(void) {
  const uint32_t now = *hardware(0x0200BFF8U); /* mtime, which counts 10,000,000 times per second */
  const uint32_t high = *hardware(0x0200BFFCU);
  const uint32_t then = now + 800U;
  *hardware(0x02004004U) = ~0U; /* mtimecmp of the first CPU, without an interrupt in between */
  *hardware(0x02004000U) = then;
  *hardware(0x02004004U) = high + (then < now ? 1U : 0U);
}

__attribute__((interrupt("machine"), aligned(4))) static void trapped(void) {
  uint32_t cause = 0;
  uint32_t address = 0;
  __asm__ volatile("csrr %0, mcause\n csrr %1, mepc" : "=r"(cause), "=r"(address));
  if (cause != 0x80000007U) {
    firmware_print("mepc ");
    firmware_print_number(address);
    firmware_print(" ");
    firmware_fail("a trap, with mcause", cause);
  }
  firmware_interrupted(address);
  next_interrupt();
}

__attribute__((used)) _Noreturn void firmware_start(void) {
  firmware_fill(bss_start, (size_t)(bss_end - bss_start), 0);
  __asm__ volatile("csrw mtvec, %0" : : "r"((uintptr_t)trapped));
  next_interrupt();
  __asm__ volatile("csrw mie, %0\n csrsi mstatus, 8" : : "r"(1U << 7U));
  firmware_run();
}

__attribute__((naked, section(".start"), used)) void start(void) {
  __asm__(".option push\n .option norelax\n la gp, __global_pointer$\n .option pop\n la sp, stack_end\n"
          " j firmware_start");
}
