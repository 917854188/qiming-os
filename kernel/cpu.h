/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_CPU_H
#define QK_CPU_H

/* GDT selectors installed by gdt_init(). 0x18 is the 16-byte TSS descriptor. */
#define GDT_KERNEL_CODE 0x08
#define GDT_KERNEL_DATA 0x10
#define GDT_TSS         0x18

/* Load the kernel's own 64-bit GDT at its final high virtual address, reload
 * the segment registers and install the TSS (with an IST stack for #DF). */
void gdt_init(void);

#endif /* QK_CPU_H */
