/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_SYSCALL_H
#define QK_SYSCALL_H

#include "idt.h"

/* Enable SYSCALL/SYSRET (EFER.SCE, STAR, LSTAR, SFMASK). Call after the GDT
 * is installed and before entering ring 3. */
void syscall_init(void);

/* Handle one system call; tf->rax holds the syscall number on entry and the
 * return value (-errno on failure) on exit. Called from syscall.asm. */
void syscall_dispatch(trap_frame_t *tf);

#endif /* QK_SYSCALL_H */
