/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_CPU_H
#define QK_CPU_H

/* Load the kernel's own 64-bit GDT at its final high virtual address. */
void gdt_init(void);

#endif /* QK_CPU_H */
