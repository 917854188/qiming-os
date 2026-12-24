/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_SCHED_H
#define QK_SCHED_H

#include "types.h"
#include "idt.h"

#define MAX_THREADS         16
#define THREAD_STACK_PAGES  4 /* 16 KiB kernel stack per thread */

typedef enum {
    THREAD_UNUSED = 0,
    THREAD_RUNNABLE,
    THREAD_RUNNING,
    THREAD_SLEEPING, /* waiting for wake_tick; woken by the timer tick */
    THREAD_DEAD,
} thread_state_t;

typedef struct thread {
    u64 rsp;          /* saved kernel stack pointer (points at a trap_frame_t) */
    u64 stack_phys;   /* physical base of the thread's stack */
    u64 kstack_top;   /* top of the kernel stack used for ring 3 -> ring 0 */
    u64 cr3;          /* user address space (PML4 phys); 0 = kernel space */
    u64 ticks;        /* timer ticks this thread has been running */
    u64 wake_tick;    /* pit tick at which a sleeping thread becomes runnable */
    int id;
    bool is_user;
    thread_state_t state;
    char name[24];
} thread_t;

/* Main thread becomes thread slot 0 ("idle"); call before enabling IRQs. */
void sched_init(void);

/* Create a runnable kernel thread executing entry() on its own stack.
 * Returns the new thread id, or -1 if no slot/stack is available. */
int sched_create(const char *name, void (*entry)(void));

/* Create a runnable ring-3 thread that starts at `entry` with user stack
 * pointer `user_rsp` in the address space whose PML4 physical address is
 * `cr3` (see paging_new_user_space()). The thread gets its own kernel stack
 * (for interrupts and syscalls) but no kernel identity otherwise.
 * Returns the new thread id, or -1 on failure. */
int sched_create_user(const char *name, u64 entry, u64 user_rsp, u64 cr3);

/* Create a runnable ring-3 thread that continues from the trap frame `src`
 * (as saved by a system call) in the address space `cr3`. Used by fork():
 * the new thread gets its own kernel stack with a copy of the frame, and
 * RAX = 0 so that the child sees a 0 return value from the fork syscall.
 * Returns the new thread id, or -1 on failure. */
int sched_clone_user(const char *name, u64 cr3, const trap_frame_t *src);

/* Replace the CR3 (user address space) of the running thread, e.g. after
 * execve() built a new address space. Installs the page table immediately. */
void sched_set_user_cr3(u64 cr3);

/* Rename the running thread (execve() changes the process name). */
void sched_set_current_name(const char *name);

/* Voluntary yield: reschedule immediately (int 0x30). */
void sched_yield(void);

/* Sleep the calling thread for at least `ticks` timer ticks (100 Hz) or
 * `ms` milliseconds. Other threads (including idle) run in the meantime. */
void sched_sleep_ticks(u64 ticks);
void sched_sleep_ms(u64 ms);

/* Called from the timer IRQ handler: accounts time and requests preemption. */
void sched_tick(void);

/* Called from interrupts.asm on the way out of every interrupt.
 * Returns the stack pointer of the thread that should resume. */
u64 sched_on_irq_exit(u64 rsp);

/* Called from interrupts.asm (thread_exit) when a thread's entry returns.
 * Marks the current thread dead and returns the next thread's stack pointer. */
u64 sched_exit_current(void);

const char *sched_current_name(void);
int sched_current_id(void);
/* Slot in the scheduler's thread table of the running thread, or -1. */
int sched_current_slot(void);
int sched_live_count(void);
const thread_t *sched_threads(int *count);
const char *sched_state_name(thread_state_t s);

#endif /* QK_SCHED_H */
