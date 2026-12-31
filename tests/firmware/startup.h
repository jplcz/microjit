// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

#pragma once

/** @file startup.h
 * @brief What the parts of the firmware need of each other. `startup.c` is for every CPU, and `cortex_m.c` and
 * `riscv.c` are for one.
 */

#include <stddef.h>
#include <stdint.h>

// --- In the file for the CPU ---

/// The debugger interface (semihosting) that QEMU provides.
uint32_t firmware_semihosting(uint32_t operation, const void *argument);

// --- In startup.c ---

void firmware_print(const char *text);
void firmware_print_number(uint32_t n);
_Noreturn void firmware_stop(uint32_t code);
_Noreturn void firmware_fail(const char *why, uint32_t n);
void firmware_copy(void *to, const void *from, size_t size);
void firmware_fill(void *to, size_t size, int value);
uint64_t firmware_divide(uint64_t a, uint64_t b, uint64_t *rest);
uint64_t firmware_divide_signed(uint64_t a, uint64_t b, uint64_t *rest);
/// To call when a timer has interrupted the instruction at @p address.
void firmware_interrupted(uintptr_t address);
/// Runs everything, once memory is as C expects it and the timer runs.
_Noreturn void firmware_run(void);

extern unsigned char code_memory[64 * 1024]; // for generated code
extern unsigned char data_start[], data_end[], data_source[], bss_start[], bss_end[];
extern uint32_t stack_end[];
