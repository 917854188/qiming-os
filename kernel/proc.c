/* SPDX-License-Identifier: GPL-2.0-only */
#include "proc.h"
#include "elf.h"
#include "sched.h"
#include "paging.h"
#include "pmm.h"
#include "layout.h"
#include "io.h"
#include "string.h"
#include "vfs.h"
#include <qiming/syscall.h>

#define MAX_PROCS 8
#define USER_STACK_TOP_ADDR USER_STACK_TOP

extern const u8 user_fault_start[];
extern const u8 user_fault_end[];
extern void syscall_do_exit(void) __attribute__((noreturn));

struct proc {
    int used;
    int pid;
    int tid;       /* scheduler thread id */
    int slot;      /* scheduler thread slot (cached) */
    u64 pml4_phys; /* PML4 physical address (loaded into CR3) */
    u64 *pml4;     /* PML4 virtual address (kernel physmap) */
    volatile int exited;
    int exit_code;
    char name[24];
};

static struct proc procs[MAX_PROCS];
static int next_pid = 1;

void proc_init(void)
{
    memset(procs, 0, sizeof(procs));
    next_pid = 1;
}

static int slot_of_tid(int tid)
{
    int count = 0;
    const thread_t *t = sched_threads(&count);
    for (int i = 0; i < count; i++) {
        if (t[i].state != THREAD_UNUSED && t[i].id == tid)
            return i;
    }
    return -1;
}

static int alloc_proc_slot(void)
{
    for (int i = 0; i < MAX_PROCS; i++) {
        if (!procs[i].used)
            return i;
    }
    return -1;
}

static int spawn_image(const u8 *image, u64 size, const char *name)
{
    u64 flags = irq_save();

    int idx = alloc_proc_slot();
    if (idx < 0) {
        irq_restore(flags);
        return -1;
    }

    u64 pml4_phys = 0;
    u64 *pml4 = paging_new_user_space(&pml4_phys);
    if (!pml4) {
        irq_restore(flags);
        return -1;
    }

    u64 entry = 0;
    if (elf_load(pml4, image, size, &entry) != 0) {
        paging_destroy_user_space(pml4_phys);
        irq_restore(flags);
        return -1;
    }

    /* User stack: USER_STACK_PAGES writable pages ending at USER_STACK_TOP. */
    for (u64 i = 0; i < USER_STACK_PAGES; i++) {
        u64 va = USER_STACK_TOP_ADDR - (u64)(USER_STACK_PAGES - i) * PAGE_SIZE;
        u64 pa = pmm_alloc_frame();
        if (!pa) {
            paging_destroy_user_space(pml4_phys);
            irq_restore(flags);
            return -1;
        }
        memset((void *)phys_to_virt(pa), 0, PAGE_SIZE);
        if (!paging_map(pml4, va, pa, PTE_USER | PTE_RW)) {
            pmm_free_frame(pa);
            paging_destroy_user_space(pml4_phys);
            irq_restore(flags);
            return -1;
        }
    }

    int pid = next_pid++;
    /* Initial user RSP is 8 mod 16, exactly as if a return address had been
     * pushed by a `call`, which is what the SysV ABI expects at _start. */
    int tid = sched_create_user(name, entry, USER_STACK_TOP_ADDR - 8, pml4_phys);
    if (tid < 0) {
        paging_destroy_user_space(pml4_phys);
        irq_restore(flags);
        return -1;
    }

    procs[idx].used = 1;
    procs[idx].pid = pid;
    procs[idx].tid = tid;
    procs[idx].slot = slot_of_tid(tid);
    procs[idx].pml4_phys = pml4_phys;
    procs[idx].pml4 = pml4;
    procs[idx].exited = 0;
    procs[idx].exit_code = 0;
    strncpy(procs[idx].name, name, sizeof(procs[idx].name) - 1);
    procs[idx].name[sizeof(procs[idx].name) - 1] = '\0';

    irq_restore(flags);
    return pid;
}

int proc_spawn_image(const u8 *image, u64 size)
{
    return spawn_image(image, size, "init");
}

int proc_spawn_path(const char *path)
{
    struct vfs_node *node = vfs_lookup(path);
    u64 size = 0;
    const u8 *image = vfs_file_data(node, &size);
    if (!image || size == 0)
        return -1;
    const char *base = path;
    for (const char *p = path; *p; p++) {
        if (*p == '/')
            base = p + 1;
    }
    if (!*base)
        base = "init";
    return spawn_image(image, size, base);
}

int proc_spawn_init(void)
{
    return proc_spawn_path("/sbin/init");
}

int proc_spawn_fault(void)
{
    return spawn_image(user_fault_start, (u64)(user_fault_end - user_fault_start), "fault");
}

static struct proc *proc_current(void)
{
    int slot = sched_current_slot();
    if (slot < 0)
        return NULL;
    int tid = sched_current_id();
    for (int i = 0; i < MAX_PROCS; i++) {
        if (procs[i].used && procs[i].slot == slot && procs[i].tid == tid)
            return &procs[i];
    }
    return NULL;
}

int proc_current_pid(void)
{
    struct proc *p = proc_current();
    return p ? p->pid : -1;
}

const char *proc_current_name(void)
{
    struct proc *p = proc_current();
    return p ? p->name : "kernel";
}

void proc_exit_current(int status)
{
    struct proc *p = proc_current();
    if (p) {
        p->exit_code = status;
        p->exited = 1;
    }
    /* Leave the dying address space before the scheduler reaps the thread;
     * the scheduler switches CR3/TSS on the next context switch. */
    write_cr3(paging_kernel_pml4_phys());
    syscall_do_exit();
}

int proc_wait(int pid, int *status)
{
    for (;;) {
        struct proc *p = NULL;
        for (int i = 0; i < MAX_PROCS; i++) {
            if (procs[i].used && procs[i].pid == pid) {
                p = &procs[i];
                break;
            }
        }
        if (!p)
            return -1;
        if (p->exited) {
            int code = p->exit_code;
            u64 pml4_phys = p->pml4_phys;
            p->used = 0;
            p->pml4_phys = 0;
            p->pml4 = NULL;
            if (status)
                *status = code;
            paging_destroy_user_space(pml4_phys);
            return 0;
        }
        /* The exiting process must run to completion before we can reap it. */
        sched_yield();
    }
}

int copy_from_user(void *dst, u64 uva, size_t n)
{
    struct proc *p = proc_current();
    if (!p)
        return -QK_EFAULT;
    u8 *d = (u8 *)dst;
    while (n > 0) {
        if (uva >= USER_ADDR_LIMIT)
            return -QK_EFAULT;
        u64 fl = 0;
        u64 pa = paging_translate_ex(p->pml4, uva, &fl);
        if (!pa || !(fl & PTE_USER))
            return -QK_EFAULT;
        size_t off = (size_t)(uva & (PAGE_SIZE - 1));
        size_t chunk = (size_t)(PAGE_SIZE - off);
        if (chunk > n)
            chunk = n;
        memcpy(d, (const u8 *)phys_to_virt(pa & ~(PAGE_SIZE - 1)) + off, chunk);
        uva += chunk;
        d += chunk;
        n -= chunk;
    }
    return 0;
}

int copy_to_user(u64 uva, const void *src, size_t n)
{
    struct proc *p = proc_current();
    if (!p)
        return -QK_EFAULT;
    const u8 *s = (const u8 *)src;
    while (n > 0) {
        if (uva >= USER_ADDR_LIMIT)
            return -QK_EFAULT;
        u64 fl = 0;
        u64 pa = paging_translate_ex(p->pml4, uva, &fl);
        if (!pa || !(fl & PTE_USER) || !(fl & PTE_RW))
            return -QK_EFAULT;
        size_t off = (size_t)(uva & (PAGE_SIZE - 1));
        size_t chunk = (size_t)(PAGE_SIZE - off);
        if (chunk > n)
            chunk = n;
        memcpy((u8 *)phys_to_virt(pa & ~(PAGE_SIZE - 1)) + off, s, chunk);
        uva += chunk;
        s += chunk;
        n -= chunk;
    }
    return 0;
}
