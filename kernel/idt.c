/* SPDX-License-Identifier: GPL-2.0-only */
#include "idt.h"
#include "io.h"
#include "panic.h"
#include "printf.h"
#include "pic.h"
#include "pit.h"
#include "keyboard.h"
#include "sched.h"
#include "string.h"

typedef struct __attribute__((packed)) {
    u16 offset_low;
    u16 selector;
    u8 ist;
    u8 type_attr;
    u16 offset_mid;
    u32 offset_high;
    u32 zero;
} idt_gate_t;

typedef struct __attribute__((packed)) {
    u16 limit;
    u64 base;
} idt_desc_t;

extern u64 isr_stub_table[]; /* 49 entries: vectors 0..48 */

static idt_gate_t idt[256] __attribute__((aligned(16)));

static const char *const exception_names[32] = {
    "#DE divide error", "#DB debug", "NMI", "#BP breakpoint",
    "#OF overflow", "#BR bound range", "#UD invalid opcode", "#NM device not available",
    "#DF double fault", "coprocessor segment overrun", "#TS invalid TSS",
    "#NP segment not present", "#SS stack-segment fault", "#GP general protection",
    "#PF page fault", "reserved", "#MF x87 FP", "#AC alignment check",
    "#MC machine check", "#XM SIMD FP", "#VE virtualization", "#CP control protection",
    "reserved", "reserved", "reserved", "reserved", "reserved", "reserved",
    "reserved", "#VC VMM communication", "#SX security", "reserved",
};

static void idt_set_gate(int vector, u64 handler, u8 type_attr, u8 ist)
{
    idt[vector].offset_low = (u16)(handler & 0xFFFF);
    idt[vector].selector = 0x08;
    idt[vector].ist = ist;
    idt[vector].type_attr = type_attr;
    idt[vector].offset_mid = (u16)((handler >> 16) & 0xFFFF);
    idt[vector].offset_high = (u32)((handler >> 32) & 0xFFFFFFFF);
    idt[vector].zero = 0;
}

void idt_init(void)
{
    memset(idt, 0, sizeof(idt));

    for (int i = 0; i < 49; i++) {
        /* #DF (vector 8) runs on the TSS IST1 stack, so a double fault
         * caused by a corrupted kernel stack can still be reported. */
        u8 ist = (i == 8) ? 1 : 0;
        idt_set_gate(i, isr_stub_table[i], 0x8E, ist);
    }

    idt_desc_t desc = {
        (u16)(sizeof(idt) - 1),
        (u64)(uintptr_t)&idt[0],
    };
    __asm__ volatile("lidt %0" : : "m"(desc) : "memory");
}

void exception_handler(trap_frame_t *tf)
{
    u32 v = (u32)tf->vector;

    /* int3 is recoverable: log it and continue after the instruction. */
    if (v == 3) {
        kprintf("[exception] #BP breakpoint at rip=%p\n", (void *)tf->rip);
        return;
    }

    u64 cr2 = read_cr2();
    u64 cr3 = read_cr3();
    panic("CPU exception %u (%s)\n"
          "  faulting RIP=%p CS=0x%llx RFLAGS=0x%llx RSP=%p SS=0x%llx\n"
          "  error=0x%llx CR2=%p CR3=%p\n"
          "  RAX=%p RBX=%p RCX=%p RDX=%p\n"
          "  RSI=%p RDI=%p RBP=%p RSP=%p\n"
          "  R8=%p R9=%p R10=%p R11=%p\n"
          "  R12=%p R13=%p R14=%p R15=%p%s",
          v, v < 32 ? exception_names[v] : "unknown",
          (void *)tf->rip, tf->cs, tf->rflags, (void *)tf->rsp, tf->ss,
          tf->error, (void *)cr2, (void *)cr3,
          (void *)tf->rax, (void *)tf->rbx, (void *)tf->rcx, (void *)tf->rdx,
          (void *)tf->rsi, (void *)tf->rdi, (void *)tf->rbp, (void *)tf->rsp,
          (void *)tf->r8, (void *)tf->r9, (void *)tf->r10, (void *)tf->r11,
          (void *)tf->r12, (void *)tf->r13, (void *)tf->r14, (void *)tf->r15,
          v == 8 ? "\n  (double fault: reported on the IST1 stack)" : "");
}

void isr_dispatch(trap_frame_t *tf)
{
    u64 v = tf->vector;

    if (v < 32) {
        exception_handler(tf);
        return;
    }

    if (v >= IRQ_BASE && v < IRQ_BASE + IRQ_COUNT) {
        u32 irq = (u32)(v - IRQ_BASE);
        if (irq == 0) {
            pit_irq();
        } else if (irq == 1) {
            keyboard_irq();
        }
        pic_eoi(irq);
        return;
    }

    if (v == VEC_YIELD) {
        /* Scheduling happens on the way out in sched_on_irq_exit(). */
        return;
    }

    kprintf("[isr] unexpected vector %llu\n", v);
}
