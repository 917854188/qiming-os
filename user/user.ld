/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Linker script for QimingOS user programs (static, non-PIE ELF64).
 * Text and read-only data form one RX segment; writable data and BSS form a
 * second RW segment.  The page gap between the two segments guarantees that
 * no page ever has to be both writable and executable.
 */
ENTRY(_start)
PHDRS
{
    text PT_LOAD FLAGS(5); /* PF_R | PF_X */
    data PT_LOAD FLAGS(6); /* PF_R | PF_W */
}
SECTIONS
{
    . = 0x400000;
    .text : { *(.text._start) *(.text*) } :text
    .rodata : { *(.rodata*) } :text
    . = ALIGN(0x1000);
    .data : { *(.data*) } :data
    .bss : { *(.bss*) *(COMMON) } :data
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
