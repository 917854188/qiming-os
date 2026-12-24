/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_CPU_H
#define QK_CPU_H

#include "types.h"

/* GDT selectors installed by gdt_init().  0x28 is the 16-byte TSS descriptor.
 * User selectors include RPL 3: user code 0x23, user data 0x1B. */
#define GDT_KERNEL_CODE 0x08
#define GDT_KERNEL_DATA 0x10
#define GDT_USER_DATA   0x1B
#define GDT_USER_CODE   0x23
#define GDT_TSS         0x28

/* Kernel stack used for ring 3 -> ring 0 transitions (TSS.rsp0), kept in
 * sync with the running thread by cpu_set_kernel_stack().  The syscall entry
 * stub reads this variable directly. */
extern u64 cpu_kstack_top;

/* Load the kernel's own 64-bit GDT at its final high virtual address, reload
 * the segment registers and install the TSS (with an IST stack for #DF). */
void gdt_init(void);

/* Set the kernel stack for the current thread (TSS.rsp0 and cpu_kstack_top). */
void cpu_set_kernel_stack(u64 top);

#endif /* QK_CPU_H */
