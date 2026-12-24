/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_IDT_H
#define QK_IDT_H

#include "types.h"

#define IRQ_BASE  0x20
#define IRQ_COUNT 16
#define VEC_YIELD 0x30
#define VEC_SYSCALL 0x31 /* marker in syscall trap frames; no IDT gate */

/* Complete register state pushed by the interrupt entry stubs. */
typedef struct {
    u64 r15, r14, r13, r12, r11, r10, r9, r8;
    u64 rdi, rsi, rbp, rbx, rdx, rcx, rax;
    u64 vector, error;
    u64 rip, cs, rflags, rsp, ss;
} trap_frame_t;

void idt_init(void);

/* Called from interrupts.asm. */
void isr_dispatch(trap_frame_t *tf);

#endif /* QK_IDT_H */
