/* SPDX-License-Identifier: GPL-2.0-only */
#include "idt.h"
#include "io.h"
#include "panic.h"
#include "printf.h"
#include "pic.h"
#include "pit.h"
#include "keyboard.h"
#include "sched.h"
#include "proc.h"
#include "serial.h"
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

/* Map a CPU exception raised in ring 3 to a POSIX-style signal number. The
 * process is terminated with exit status 128 + signal, and the kernel keeps
 * running: a buggy user program must never take the machine down. */
static int user_fault_signal(u32 v)
{
    switch (v) {
    case 0:  /* #DE divide error */
        return 8;  /* SIGFPE */
    case 1:  /* #DB debug */
    case 3:  /* #BP breakpoint */
        return 5;  /* SIGTRAP */
    case 6:  /* #UD invalid opcode */
        return 4;  /* SIGILL */
    case 7:  /* #NM device not available */
        return 4;  /* SIGILL */
    case 8:  /* #DF (should never come from ring 3) */
    case 9:
    case 10: /* #TS */
    case 11: /* #NP */
    case 12: /* #SS */
    case 13: /* #GP */
    case 14: /* #PF */
        return 11; /* SIGSEGV */
    case 17: /* #AC alignment check */
    case 19: /* #XM SIMD FP */
        return 7;  /* SIGBUS */
    default:
        return 11; /* SIGSEGV */
    }
}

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
    u64 cr2 = read_cr2();

    /* A fault raised while executing in ring 3 only kills that process. */
    if ((tf->cs & 3) == 3) {
        int sig = user_fault_signal(v);
        int pid = proc_current_pid();
        const char *name = proc_current_name();
        kprintf("[fault] pid %d (%s): CPU exception %u (%s) at rip=%p error=0x%llx cr2=%p\n"
                "[fault] pid %d (%s): killed by signal %d (status %d)\n",
                pid, name, v, v < 32 ? exception_names[v] : "unknown",
                (void *)tf->rip, tf->error, (void *)cr2,
                pid, name, sig, 128 + sig);
        proc_exit_current(128 + sig);
    }

    /* int3 is recoverable in kernel mode: log it and continue. */
    if (v == 3) {
        kprintf("[exception] #BP breakpoint at rip=%p\n", (void *)tf->rip);
        return;
    }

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
            /* A process spinning in ring 3 (no syscalls) still takes queued
             * signals on the timer tick. */
            if ((tf->cs & 3) == 3)
                proc_check_signals(tf);
        } else if (irq == 1) {
            keyboard_irq();
        } else if (irq == 4) {
            serial_irq_handler();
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
