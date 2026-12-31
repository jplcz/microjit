/* SPDX-FileCopyrightText: 2026 Jarosław Pelczar
 *
 * SPDX-License-Identifier: BSD-2-Clause */

/* QEMU's `virt` board, which starts at the beginning of its memory. */
MEMORY {
  ram (rwx) : ORIGIN = 0x80000000, LENGTH = 16M
}

ENTRY(start)

SECTIONS {
  .text : { KEEP(*(.start)) *(.text*) *(.rodata*) *(.srodata*) . = ALIGN(16); } > ram
  .data : { *(.data*) __global_pointer$ = . + 0x800; *(.sdata*) . = ALIGN(16); } > ram
  .bss (NOLOAD) : { bss_start = .; *(.sbss*) *(.bss*) *(COMMON) . = ALIGN(16); bss_end = .; } > ram
  stack_end = ORIGIN(ram) + LENGTH(ram);
  /DISCARD/ : { *(.riscv.attributes) *(.comment) *(.note*) *(.eh_frame*) }
}
