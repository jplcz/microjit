// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/* What firmware.cpp needs to run without a system: the start, a timer, output, and functions that compilers call. */

#include <stddef.h>
#include <stdint.h>

/* --- Output, through the debugger interface (semihosting) that QEMU provides --- */

static uint32_t semihosting(uint32_t operation, const void *argument) {
  register uint32_t r0 __asm__("r0") = operation;
  register const void *r1 __asm__("r1") = argument;
  __asm__ volatile("bkpt 0xAB" : "+r"(r0) : "r"(r1) : "memory", "cc");
  return r0;
}
void firmware_print(const char *text) { semihosting(0x04, text); }
static void print_number(uint32_t n) {
  char digits[11] = {0};
  size_t at = 10;
  do {
    digits[--at] = (char)('0' + n % 10U);
    n /= 10U;
  } while (n != 0U);
  firmware_print(digits + at);
}
_Noreturn static void stop(uint32_t code) {
  const uint32_t block[2] = {0x20026U, code}; /* the application has ended */
  semihosting(0x20, block);
  for (;;) {
  }
}
_Noreturn void firmware_fail(const char *why, uint32_t n) {
  firmware_print("FAILED: ");
  firmware_print(why);
  firmware_print(" ");
  print_number(n);
  firmware_print("\n");
  stop(1);
}
_Noreturn void microjit_test_panic(const char *expression, const char *file, int line, const char *message) {
  (void)file;
  (void)message;
  firmware_fail(expression, (uint32_t)line);
}

/* --- The functions that compilers call --- */

/* `volatile`, or the compiler would turn the loops into calls of the functions they are in. */
static void copy(void *to, const void *from, size_t size) {
  volatile unsigned char *const a = to;
  const unsigned char *const b = from;
  if ((uintptr_t)to <= (uintptr_t)from) {
    for (size_t i = 0; i < size; ++i) {
      a[i] = b[i];
    }
  } else {
    for (size_t i = size; i > 0U; --i) {
      a[i - 1U] = b[i - 1U];
    }
  }
}
static void fill(void *to, size_t size, int value) {
  volatile unsigned char *const a = to;
  for (size_t i = 0; i < size; ++i) {
    a[i] = (unsigned char)value;
  }
}
void *memcpy(void *to, const void *from, size_t size) {
  copy(to, from, size);
  return to;
}
void *memmove(void *to, const void *from, size_t size) {
  copy(to, from, size);
  return to;
}
void *memset(void *to, int value, size_t size) {
  fill(to, size, value);
  return to;
}
int memcmp(const void *a, const void *b, size_t size) {
  const volatile unsigned char *const x = a;
  const volatile unsigned char *const y = b;
  for (size_t i = 0; i < size; ++i) {
    const int difference = x[i] - y[i];
    if (difference != 0) {
      return difference;
    }
  }
  return 0;
}
size_t strlen(const char *text) {
  const volatile char *const s = text;
  size_t n = 0;
  while (s[n] != 0) {
    ++n;
  }
  return n;
}
void *memchr(const void *in, int value, size_t size) {
  const volatile unsigned char *const bytes = in;
  for (size_t i = 0; i < size; ++i) {
    if (bytes[i] == (unsigned char)value) {
      return (void *)((uintptr_t)in + i);
    }
  }
  return NULL;
}
/* Arm's names for the same, some of which take their arguments in another order. */
#define ARM_NAMES(suffix)                                                                                              \
  void __aeabi_memcpy##suffix(void *to, const void *from, size_t size) { copy(to, from, size); }                       \
  void __aeabi_memmove##suffix(void *to, const void *from, size_t size) { copy(to, from, size); }                      \
  void __aeabi_memset##suffix(void *to, size_t size, int value) { fill(to, size, value); }                             \
  void __aeabi_memclr##suffix(void *to, size_t size) { fill(to, size, 0); }
ARM_NAMES()
ARM_NAMES(4)
ARM_NAMES(8)

__attribute__((used)) uint64_t firmware_divide(uint64_t a, uint64_t b, uint64_t *rest) {
  uint64_t quotient = 0;
  uint64_t left = 0;
  for (int i = 63; i >= 0; --i) {
    const uint64_t carries = left >> 63U;
    left = left << 1U | (a >> i & 1U);
    if (carries != 0U || left >= b) {
      left -= b;
      quotient |= (uint64_t)1 << i;
    }
  }
  *rest = left;
  return quotient;
}
__attribute__((used)) uint64_t firmware_divide_signed(uint64_t a, uint64_t b, uint64_t *rest) {
  const uint64_t a_negative = a >> 63U;
  const uint64_t b_negative = b >> 63U;
  const uint64_t q = firmware_divide(a_negative ? 0U - a : a, b_negative ? 0U - b : b, rest);
  *rest = a_negative ? 0U - *rest : *rest;
  return a_negative != b_negative ? 0U - q : q;
}
/* The quotient in r0 and r1, and the remainder in r2 and r3. */
#define DIVISION(name, function)                                                                                       \
  __attribute__((naked)) void name(void) {                                                                             \
    __asm__("push {lr}\n sub sp, #12\n mov r12, sp\n str r12, [sp, #-8]!\n bl " #function                              \
            "\n ldrd r2, r3, [sp, #8]\n add sp, #20\n pop {pc}");                                                      \
  }
DIVISION(__aeabi_uldivmod, firmware_divide)
DIVISION(__aeabi_ldivmod, firmware_divide_signed)

/* --- Start and interrupts --- */

extern unsigned char data_start[], data_end[], data_source[], bss_start[], bss_end[];
extern uint32_t stack_end[];
void firmware_main(void);

__attribute__((aligned(64))) unsigned char code_memory[64 * 1024]; /* for generated code */

static volatile uint32_t *hardware(uintptr_t at) { return (volatile uint32_t *)at; }

static volatile uint32_t interrupts;
static volatile uint32_t interrupts_in_code; /* those of generated code */
__attribute__((used)) void firmware_timer(const uint32_t *pushed) {
  interrupts = interrupts + 1U;
  if (pushed[6] - (uintptr_t)code_memory < sizeof code_memory) {
    interrupts_in_code = interrupts_in_code + 1U;
  }
}
__attribute__((naked)) static void timer(void) { __asm__("mov r0, sp\n b firmware_timer"); }
static void fault(void) { firmware_fail("a fault, with CFSR", *hardware(0xE000ED28U)); }

_Noreturn void reset(void) {
  copy(data_start, data_source, (size_t)(data_end - data_start));
  fill(bss_start, (size_t)(bss_end - bss_start), 0);
  *hardware(0xE000ED14U) |= 1U << 4U; /* CCR: fault on division by 0 */
  *hardware(0xE000E014U) = 1999;      /* SysTick */
  *hardware(0xE000E018U) = 0;
  *hardware(0xE000E010U) = 7;
  firmware_main();
  print_number(interrupts);
  firmware_print(" interrupts, of which in generated code: ");
  print_number(interrupts_in_code);
  firmware_print("\n");
  if (interrupts_in_code == 0U) {
    firmware_fail("the timer never interrupted generated code", 0);
  }
  stop(0);
}

typedef void (*handler)(void);
__attribute__((section(".vectors"), used)) static const handler vectors[16] = {
    (handler)stack_end, reset, fault, fault, fault, fault, fault, 0, 0, 0, 0, fault, 0, 0, fault, timer};
