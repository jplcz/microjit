// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/* What firmware.cpp needs to run without a system, on any CPU: output, functions that compilers call, and counting
 * interrupts. */

#include "startup.h"

void firmware_print(const char *text) { firmware_semihosting(0x04, text); }
void firmware_print_number(uint32_t n) {
  char digits[11] = {0};
  size_t at = 10;
  do {
    digits[--at] = (char)('0' + n % 10U);
    n /= 10U;
  } while (n != 0U);
  firmware_print(digits + at);
}
_Noreturn void firmware_stop(uint32_t code) {
  const uint32_t block[2] = {0x20026U, code}; /* the application has ended */
  firmware_semihosting(0x20, block);
  for (;;) {
  }
}
_Noreturn void firmware_fail(const char *why, uint32_t n) {
  firmware_print("FAILED: ");
  firmware_print(why);
  firmware_print(" ");
  firmware_print_number(n);
  firmware_print("\n");
  firmware_stop(1);
}
_Noreturn void microjit_test_panic(const char *expression, const char *file, int line, const char *message) {
  (void)file;
  (void)message;
  firmware_fail(expression, (uint32_t)line);
}

/* --- The functions that compilers call --- */

/* `volatile`, or the compiler would turn the loops into calls of the functions they are in. */
void firmware_copy(void *to, const void *from, size_t size) {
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
void firmware_fill(void *to, size_t size, int value) {
  volatile unsigned char *const a = to;
  for (size_t i = 0; i < size; ++i) {
    a[i] = (unsigned char)value;
  }
}
void *memcpy(void *to, const void *from, size_t size) {
  firmware_copy(to, from, size);
  return to;
}
void *memmove(void *to, const void *from, size_t size) {
  firmware_copy(to, from, size);
  return to;
}
void *memset(void *to, int value, size_t size) {
  firmware_fill(to, size, value);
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
uint64_t firmware_divide(uint64_t a, uint64_t b, uint64_t *rest) {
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
uint64_t firmware_divide_signed(uint64_t a, uint64_t b, uint64_t *rest) {
  const uint64_t a_negative = a >> 63U;
  const uint64_t b_negative = b >> 63U;
  const uint64_t q = firmware_divide(a_negative ? 0U - a : a, b_negative ? 0U - b : b, rest);
  *rest = a_negative ? 0U - *rest : *rest;
  return a_negative != b_negative ? 0U - q : q;
}

/* --- Everything --- */

__attribute__((aligned(64))) unsigned char code_memory[64 * 1024];

static volatile uint32_t interrupts;
static volatile uint32_t interrupts_in_code; /* those of generated code */
void firmware_interrupted(uintptr_t address) {
  interrupts = interrupts + 1U;
  if (address - (uintptr_t)code_memory < sizeof code_memory) {
    interrupts_in_code = interrupts_in_code + 1U;
  }
}

void firmware_main(void); /* in firmware.cpp */
_Noreturn void firmware_run(void) {
  firmware_main();
  firmware_print_number(interrupts);
  firmware_print(" interrupts, of which in generated code: ");
  firmware_print_number(interrupts_in_code);
  firmware_print("\n");
  if (interrupts_in_code == 0U) {
    firmware_fail("the timer never interrupted generated code", 0);
  }
  firmware_stop(0);
}
