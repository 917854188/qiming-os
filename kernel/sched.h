/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_SCHED_H
#define QK_SCHED_H

#include "types.h"
#include "idt.h"

#define MAX_THREADS         8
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
    u64 ticks;        /* timer ticks this thread has been running */
    u64 wake_tick;    /* pit tick at which a sleeping thread becomes runnable */
    int id;
    thread_state_t state;
    char name[24];
} thread_t;

/* Main thread becomes thread slot 0 ("idle"); call before enabling IRQs. */
void sched_init(void);

/* Create a runnable kernel thread executing entry() on its own stack.
 * Returns the new thread id, or -1 if no slot/stack is available. */
int sched_create(const char *name, void (*entry)(void));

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
int sched_live_count(void);
const thread_t *sched_threads(int *count);
const char *sched_state_name(thread_state_t s);

#endif /* QK_SCHED_H */
