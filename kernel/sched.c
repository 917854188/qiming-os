/* SPDX-License-Identifier: GPL-2.0-only */
#include "sched.h"
#include "layout.h"
#include "string.h"
#include "io.h"
#include "pmm.h"
#include "pit.h"
#include "cpu.h"
#include "paging.h"

/*
 * Preemptive round-robin scheduler for kernel threads and ring-3 threads.
 *
 * Every thread owns a kernel stack. Interrupts are taken on the currently
 * running thread's stack and the interrupt exit path in interrupts.asm hands
 * the saved trap frame pointer to sched_on_irq_exit(), which may return a
 * different thread's frame. Context switching is therefore just "return
 * another rsp" plus, when threads of different address spaces are involved,
 * switching CR3 and the TSS rsp0 (and hence the stack used by SYSCALL).
 * Kernel threads run in the kernel address space (cr3 == 0); user threads
 * carry their own PML4 physical address.
 */

extern void thread_trampoline(void); /* interrupts.asm */
extern void thread_exit(void);       /* interrupts.asm */

static thread_t threads[MAX_THREADS];
static int current = -1;          /* slot of the running thread; -1 before first capture */
static int next_tid = 1;
static volatile int need_resched;
static volatile int sched_active;
static u64 pending_free_phys;     /* stack of a thread that exited, freed later */
static u64 active_cr3;            /* CR3 currently loaded (kernel PML4 phys at boot) */

/* Make `slot` the thread whose address space and kernel stack are active. */
static void activate_thread(int slot)
{
    if (threads[slot].kstack_top)
        cpu_set_kernel_stack(threads[slot].kstack_top);
    u64 want = threads[slot].cr3 ? threads[slot].cr3 : paging_kernel_pml4_phys();
    if (want != active_cr3) {
        active_cr3 = want;
        write_cr3(want);
    }
}

static int live_count(void)
{
    int n = 0;
    for (int i = 0; i < MAX_THREADS; i++) {
        if (threads[i].state == THREAD_RUNNABLE || threads[i].state == THREAD_RUNNING)
            n++;
    }
    return n;
}

void sched_init(void)
{
    memset(threads, 0, sizeof(threads));
    strncpy(threads[0].name, "idle", sizeof(threads[0].name) - 1);
    threads[0].id = 0;
    threads[0].state = THREAD_RUNNING;
    next_tid = 1;
    current = -1;
    need_resched = 0;
    sched_active = 0;
    pending_free_phys = 0;
    active_cr3 = paging_kernel_pml4_phys();
    cpu_set_kernel_stack(0);
}

int sched_create(const char *name, void (*entry)(void))
{
    u64 flags = irq_save();

    int slot = -1;
    for (int i = 0; i < MAX_THREADS; i++) {
        if (threads[i].state == THREAD_UNUSED || threads[i].state == THREAD_DEAD) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        irq_restore(flags);
        return -1;
    }

    u64 pa = pmm_alloc_frames(THREAD_STACK_PAGES);
    if (!pa) {
        irq_restore(flags);
        return -1;
    }

    u64 stack = (u64)phys_to_virt(pa);
    memset((void *)stack, 0, THREAD_STACK_PAGES * PAGE_SIZE);
    u64 top = ALIGN_DOWN(stack + THREAD_STACK_PAGES * PAGE_SIZE, 16);

    trap_frame_t *tf = (trap_frame_t *)(top - sizeof(trap_frame_t));
    tf->rip = (u64)thread_trampoline;
    tf->cs = 0x08;
    tf->rflags = 0x202; /* IF = 1: interrupts are enabled when the thread starts */
    tf->rsp = top;
    tf->ss = 0x10;
    tf->rdi = (u64)entry; /* thread_trampoline calls rdi */

    threads[slot].rsp = (u64)tf;
    threads[slot].stack_phys = pa;
    threads[slot].kstack_top = top;
    threads[slot].cr3 = 0;
    threads[slot].ticks = 0;
    threads[slot].wake_tick = 0;
    threads[slot].id = next_tid++;
    threads[slot].is_user = false;
    threads[slot].state = THREAD_RUNNABLE;
    strncpy(threads[slot].name, name, sizeof(threads[slot].name) - 1);
    threads[slot].name[sizeof(threads[slot].name) - 1] = '\0';

    int id = threads[slot].id;
    irq_restore(flags);
    return id;
}

int sched_create_user(const char *name, u64 entry, u64 user_rsp, u64 cr3)
{
    u64 flags = irq_save();

    int slot = -1;
    for (int i = 0; i < MAX_THREADS; i++) {
        if (threads[i].state == THREAD_UNUSED || threads[i].state == THREAD_DEAD) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        irq_restore(flags);
        return -1;
    }

    u64 pa = pmm_alloc_frames(THREAD_STACK_PAGES);
    if (!pa) {
        irq_restore(flags);
        return -1;
    }

    u64 stack = (u64)phys_to_virt(pa);
    memset((void *)stack, 0, THREAD_STACK_PAGES * PAGE_SIZE);
    u64 top = ALIGN_DOWN(stack + THREAD_STACK_PAGES * PAGE_SIZE, 16);

    /* First entry into ring 3 goes through iretq from the common exit path:
     * rip/cs/rflags/rsp/ss are popped from this frame. */
    trap_frame_t *tf = (trap_frame_t *)(top - sizeof(trap_frame_t));
    tf->rip = entry;
    tf->cs = GDT_USER_CODE;
    tf->rflags = 0x202; /* IF = 1: interrupts enabled in user mode */
    tf->rsp = user_rsp;
    tf->ss = GDT_USER_DATA;

    threads[slot].rsp = (u64)tf;
    threads[slot].stack_phys = pa;
    threads[slot].kstack_top = top;
    threads[slot].cr3 = cr3;
    threads[slot].ticks = 0;
    threads[slot].wake_tick = 0;
    threads[slot].id = next_tid++;
    threads[slot].is_user = true;
    threads[slot].state = THREAD_RUNNABLE;
    strncpy(threads[slot].name, name, sizeof(threads[slot].name) - 1);
    threads[slot].name[sizeof(threads[slot].name) - 1] = '\0';

    int id = threads[slot].id;
    irq_restore(flags);
    return id;
}

int sched_clone_user(const char *name, u64 cr3, const trap_frame_t *src)
{
    u64 flags = irq_save();

    int slot = -1;
    for (int i = 0; i < MAX_THREADS; i++) {
        if (threads[i].state == THREAD_UNUSED || threads[i].state == THREAD_DEAD) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        irq_restore(flags);
        return -1;
    }

    u64 pa = pmm_alloc_frames(THREAD_STACK_PAGES);
    if (!pa) {
        irq_restore(flags);
        return -1;
    }

    u64 stack = (u64)phys_to_virt(pa);
    memset((void *)stack, 0, THREAD_STACK_PAGES * PAGE_SIZE);
    u64 top = ALIGN_DOWN(stack + THREAD_STACK_PAGES * PAGE_SIZE, 16);

    /* The child resumes where the parent's syscall entry left user mode:
     * same registers, flags and user stack pointer, except RAX = 0 so the
     * fork() call appears to return 0 in the child. */
    trap_frame_t *tf = (trap_frame_t *)(top - sizeof(trap_frame_t));
    *tf = *src;
    tf->rax = 0;
    tf->cs = GDT_USER_CODE;
    tf->ss = GDT_USER_DATA;
    tf->rflags = 0x202; /* IF = 1, reserved bit 1 set */
    tf->vector = 0;
    tf->error = 0;

    threads[slot].rsp = (u64)tf;
    threads[slot].stack_phys = pa;
    threads[slot].kstack_top = top;
    threads[slot].cr3 = cr3;
    threads[slot].ticks = 0;
    threads[slot].wake_tick = 0;
    threads[slot].id = next_tid++;
    threads[slot].is_user = true;
    threads[slot].state = THREAD_RUNNABLE;
    strncpy(threads[slot].name, name, sizeof(threads[slot].name) - 1);
    threads[slot].name[sizeof(threads[slot].name) - 1] = '\0';

    int id = threads[slot].id;
    irq_restore(flags);
    return id;
}

void sched_set_user_cr3(u64 cr3)
{
    u64 flags = irq_save();
    if (current >= 0) {
        threads[current].cr3 = cr3;
        active_cr3 = cr3;
        write_cr3(cr3);
    }
    irq_restore(flags);
}

void sched_set_current_name(const char *name)
{
    u64 flags = irq_save();
    if (current >= 0) {
        strncpy(threads[current].name, name, sizeof(threads[current].name) - 1);
        threads[current].name[sizeof(threads[current].name) - 1] = '\0';
    }
    irq_restore(flags);
}

void sched_yield(void)
{
    __asm__ volatile("int %0" : : "i"(VEC_YIELD) : "memory");
}

void sched_tick(void)
{
    if (current < 0)
        return;
    threads[current].ticks++;

    /* Wake sleepers whose deadline has passed. sched_tick() runs after the
     * PIT has incremented its tick counter, so pit_ticks() is "now". */
    u64 now = pit_ticks();
    for (int i = 0; i < MAX_THREADS; i++) {
        if (threads[i].state == THREAD_SLEEPING && threads[i].wake_tick <= now) {
            threads[i].state = THREAD_RUNNABLE;
            threads[i].wake_tick = 0;
        }
    }

    if (live_count() > 1)
        need_resched = 1;
}

void sched_sleep_ticks(u64 ticks)
{
    if (ticks == 0) {
        sched_yield();
        return;
    }

    u64 flags = irq_save();
    if (current < 0 || threads[current].state != THREAD_RUNNING) {
        irq_restore(flags);
        return;
    }
    threads[current].wake_tick = pit_ticks() + ticks;
    threads[current].state = THREAD_SLEEPING;
    /* Enter the scheduler through the software yield vector. Interrupts
     * stay disabled until this thread is scheduled again and iretq brings
     * back the saved RFLAGS; irq_restore() re-enables them on return. */
    __asm__ volatile("int %0" : : "i"(VEC_YIELD) : "memory");
    irq_restore(flags);
}

void sched_sleep_ms(u64 ms)
{
    u64 ticks = (ms * HZ + 999) / 1000;
    if (ticks == 0)
        ticks = 1;
    sched_sleep_ticks(ticks);
}

u64 sched_on_irq_exit(u64 rsp)
{
    trap_frame_t *tf = (trap_frame_t *)rsp;

    /* Exceptions (other than the yield vector) never reschedule. */
    if (tf->vector < 32)
        return rsp;

    u64 flags = irq_save();
    if (sched_active) {
        irq_restore(flags);
        return rsp;
    }
    sched_active = 1;

    /* Safe reclamation point: we are running on the current thread's stack,
     * never on the stack of a thread that exited earlier. */
    if (pending_free_phys) {
        u64 pa = pending_free_phys;
        pending_free_phys = 0;
        pmm_free_frames(pa, THREAD_STACK_PAGES);
    }

    if (current < 0) {
        current = 0; /* the main/idle thread is captured lazily here */
        threads[0].state = THREAD_RUNNING;
    }

    threads[current].rsp = rsp;
    if (threads[current].state == THREAD_RUNNING)
        threads[current].state = THREAD_RUNNABLE;

    if (need_resched || tf->vector == VEC_YIELD) {
        need_resched = 0;
        int next = -1;
        for (int k = 1; k <= MAX_THREADS; k++) {
            int i = (current + k) % MAX_THREADS;
            if (threads[i].state == THREAD_RUNNABLE) {
                next = i;
                break;
            }
        }
        if (next >= 0) {
            threads[next].state = THREAD_RUNNING;
            if (next != current) {
                activate_thread(next);
                rsp = threads[next].rsp;
            }
            current = next;
        } else {
            threads[current].state = THREAD_RUNNING;
        }
    } else {
        threads[current].state = THREAD_RUNNING;
    }

    sched_active = 0;
    irq_restore(flags);
    return rsp;
}

u64 sched_exit_current(void)
{
    /* Called with interrupts disabled (cli in thread_exit). */
    int me = current;

    if (me >= 0) {
        u64 old_pending = pending_free_phys;
        u64 stack = threads[me].stack_phys;
        /* Reap the slot immediately so `threads` no longer lists exited
         * threads and the slot can be reused by the next sched_create(). */
        threads[me].state = THREAD_UNUSED;
        threads[me].rsp = 0;
        threads[me].stack_phys = 0;
        threads[me].kstack_top = 0;
        threads[me].cr3 = 0;
        threads[me].is_user = false;
        threads[me].ticks = 0;
        threads[me].wake_tick = 0;
        threads[me].name[0] = '\0';
        pending_free_phys = stack;
        if (old_pending && old_pending != pending_free_phys)
            pmm_free_frames(old_pending, THREAD_STACK_PAGES);
    }

    int start = (me < 0) ? 0 : me;
    int next = -1;
    for (int k = 1; k <= MAX_THREADS; k++) {
        int i = (start + k) % MAX_THREADS;
        if (threads[i].state == THREAD_RUNNABLE) {
            next = i;
            break;
        }
    }
    if (next < 0)
        next = 0; /* the idle thread never exits */

    threads[next].state = THREAD_RUNNING;
    activate_thread(next);
    current = next;
    return threads[next].rsp;
}

int sched_current_slot(void)
{
    return current;
}

const char *sched_current_name(void)
{
    return threads[current < 0 ? 0 : current].name;
}

int sched_current_id(void)
{
    return threads[current < 0 ? 0 : current].id;
}

int sched_live_count(void)
{
    return live_count();
}

const thread_t *sched_threads(int *count)
{
    if (count)
        *count = MAX_THREADS;
    return threads;
}

const char *sched_state_name(thread_state_t s)
{
    switch (s) {
    case THREAD_RUNNABLE: return "runnable";
    case THREAD_RUNNING:  return "running";
    case THREAD_SLEEPING: return "sleeping";
    case THREAD_DEAD:     return "dead";
    case THREAD_UNUSED:
    default:              return "unused";
    }
}
