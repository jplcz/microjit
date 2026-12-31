/* SPDX-FileCopyrightText: 2026 Jarosław Pelczar
 *
 * SPDX-License-Identifier: BSD-2-Clause */

/* Arm's MPS2 boards, as QEMU has them. */
MEMORY {
  code (rx) : ORIGIN = 0x00000000, LENGTH = 4M
  ram (rwx) : ORIGIN = 0x20000000, LENGTH = 4M
}

ENTRY(reset)

SECTIONS {
  .text : { KEEP(*(.vectors)) *(.text*) *(.rodata*) . = ALIGN(8); } > code
  .ARM.exidx : { *(.ARM.exidx*) . = ALIGN(8); } > code
  .data : { data_start = .; *(.data*) . = ALIGN(8); data_end = .; } > ram AT > code
  data_source = LOADADDR(.data);
  .bss (NOLOAD) : { bss_start = .; *(.bss*) *(COMMON) . = ALIGN(8); bss_end = .; } > ram
  stack_end = ORIGIN(ram) + LENGTH(ram);
  /DISCARD/ : { *(.ARM.attributes) *(.comment) *(.note*) }
}
