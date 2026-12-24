/* SPDX-License-Identifier: GPL-2.0-only */
#include "proc.h"
#include "elf.h"
#include "sched.h"
#include "paging.h"
#include "pmm.h"
#include "layout.h"
#include "io.h"
#include "cpu.h"
#include "string.h"
#include "vfs.h"
#include <qiming/syscall.h>

#define MAX_PROCS 16
#define USER_STACK_TOP_ADDR USER_STACK_TOP
#define EXEC_MAX_ARGS 32
#define EXEC_MAX_ARG_LEN 128

extern const u8 user_fault_start[];
extern const u8 user_fault_end[];
extern void syscall_do_exit(void) __attribute__((noreturn));

struct proc {
    int used;
    int pid;
    int parent_pid; /* pid of the forking process, or -1 if kernel-spawned */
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

static struct proc *proc_current(void);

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

/* Map USER_STACK_PAGES zeroed writable pages ending at USER_STACK_TOP.
 * Returns 0 on success, -1 if a frame or page table cannot be allocated. */
static int map_user_stack(u64 *pml4)
{
    for (u64 i = 0; i < USER_STACK_PAGES; i++) {
        u64 va = USER_STACK_TOP_ADDR - (u64)(USER_STACK_PAGES - i) * PAGE_SIZE;
        u64 pa = pmm_alloc_frame();
        if (!pa)
            return -1;
        memset((void *)phys_to_virt(pa), 0, PAGE_SIZE);
        if (!paging_map(pml4, va, pa, PTE_USER | PTE_RW)) {
            pmm_free_frame(pa);
            return -1;
        }
    }
    return 0;
}

/* Write `n` bytes into the user address space `pml4` (used by execve() to
 * place argument strings and the initial stack before switching to it). */
static int space_write(u64 *pml4, u64 uva, const void *src, size_t n)
{
    const u8 *s = (const u8 *)src;
    while (n > 0) {
        if (uva >= USER_ADDR_LIMIT)
            return -QK_EFAULT;
        u64 fl = 0;
        u64 pa = paging_translate_ex(pml4, uva, &fl);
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

    if (map_user_stack(pml4) != 0) {
        paging_destroy_user_space(pml4_phys);
        irq_restore(flags);
        return -1;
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
    procs[idx].parent_pid = -1;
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

int proc_fork(const trap_frame_t *tf)
{
    u64 flags = irq_save();

    struct proc *parent = proc_current();
    if (!parent) {
        irq_restore(flags);
        return -QK_EPERM;
    }

    int idx = alloc_proc_slot();
    if (idx < 0) {
        irq_restore(flags);
        return -QK_EAGAIN;
    }

    u64 child_phys = 0;
    u64 *child = paging_new_user_space(&child_phys);
    if (!child) {
        irq_restore(flags);
        return -QK_ENOMEM;
    }

    /* Duplicate every mapped user page. The stack pages are mapped too, so
     * the child continues on its own copy of the stack and syscall frame. */
    for (u64 va = USER_IMAGE_MIN_ADDR; va < USER_STACK_TOP_ADDR; va += PAGE_SIZE) {
        u64 fl = 0;
        u64 pa = paging_translate_ex(parent->pml4, va, &fl);
        if (!pa || !(fl & PTE_USER))
            continue;
        u64 npa = pmm_alloc_frame();
        if (!npa) {
            paging_destroy_user_space(child_phys);
            irq_restore(flags);
            return -QK_ENOMEM;
        }
        memcpy((void *)phys_to_virt(npa),
               (const void *)phys_to_virt(pa & ~(PAGE_SIZE - 1)), PAGE_SIZE);
        if (!paging_map(child, va, npa, PTE_USER | (fl & PTE_RW) | PTE_PRESENT)) {
            pmm_free_frame(npa);
            paging_destroy_user_space(child_phys);
            irq_restore(flags);
            return -QK_ENOMEM;
        }
    }

    int pid = next_pid++;
    int tid = sched_clone_user(parent->name, child_phys, tf);
    if (tid < 0) {
        paging_destroy_user_space(child_phys);
        irq_restore(flags);
        return -QK_EAGAIN;
    }

    procs[idx].used = 1;
    procs[idx].pid = pid;
    procs[idx].parent_pid = parent->pid;
    procs[idx].tid = tid;
    procs[idx].slot = slot_of_tid(tid);
    procs[idx].pml4_phys = child_phys;
    procs[idx].pml4 = child;
    procs[idx].exited = 0;
    procs[idx].exit_code = 0;
    strncpy(procs[idx].name, parent->name, sizeof(procs[idx].name) - 1);
    procs[idx].name[sizeof(procs[idx].name) - 1] = '\0';

    irq_restore(flags);
    return pid;
}

static const char *path_basename(const char *path)
{
    const char *base = path;
    for (const char *p = path; *p; p++) {
        if (*p == '/')
            base = p + 1;
    }
    return *base ? base : path;
}

int proc_execve(const char *path, u64 uargv, trap_frame_t *tf)
{
    struct proc *p = proc_current();
    if (!p)
        return -QK_EPERM;

    struct vfs_node *node = vfs_lookup(path);
    u64 size = 0;
    const u8 *image = vfs_file_data(node, &size);
    if (!image || size == 0)
        return -QK_ENOENT;

    /* Copy the argument strings out of the old address space before it is
     * torn down. */
    char args[EXEC_MAX_ARGS][EXEC_MAX_ARG_LEN];
    int argc = 0;
    if (uargv) {
        for (; argc < EXEC_MAX_ARGS; argc++) {
            u64 ptr = 0;
            if (copy_from_user(&ptr, uargv + (u64)argc * sizeof(u64), sizeof(ptr)) != 0)
                return -QK_EFAULT;
            if (!ptr)
                break;
            int r = copy_string_from_user(args[argc], ptr, EXEC_MAX_ARG_LEN);
            if (r != 0)
                return r;
        }
        if (argc == EXEC_MAX_ARGS) {
            u64 ptr = 0;
            if (copy_from_user(&ptr, uargv + (u64)argc * sizeof(u64), sizeof(ptr)) != 0)
                return -QK_EFAULT;
            if (ptr != 0)
                return -QK_E2BIG;
        }
    }
    if (argc == 0) {
        strncpy(args[0], path, EXEC_MAX_ARG_LEN - 1);
        args[0][EXEC_MAX_ARG_LEN - 1] = '\0';
        argc = 1;
    }

    /* Build the replacement address space in full before committing. */
    u64 new_phys = 0;
    u64 *newp = paging_new_user_space(&new_phys);
    if (!newp)
        return -QK_ENOMEM;

    u64 entry = 0;
    if (elf_load(newp, image, size, &entry) != 0) {
        paging_destroy_user_space(new_phys);
        return -QK_EINVAL;
    }
    if (map_user_stack(newp) != 0) {
        paging_destroy_user_space(new_phys);
        return -QK_ENOMEM;
    }

    /* Argument strings go near the top of the user stack; the initial frame
     * ([argc][argv[0..argc-1]][NULL][envp NULL]) is placed below them and
     * the final RSP is 16-byte aligned. */
    u64 stack_low = USER_STACK_TOP_ADDR - (u64)USER_STACK_PAGES * PAGE_SIZE;
    u64 sp = USER_STACK_TOP_ADDR;
    u64 arg_ptrs[EXEC_MAX_ARGS];
    for (int i = argc - 1; i >= 0; i--) {
        size_t len = strlen(args[i]) + 1;
        if (sp - len < stack_low) {
            paging_destroy_user_space(new_phys);
            return -QK_E2BIG;
        }
        sp -= len;
        if (space_write(newp, sp, args[i], len) != 0) {
            paging_destroy_user_space(new_phys);
            return -QK_EFAULT;
        }
        arg_ptrs[i] = sp;
    }

    u64 words = (u64)argc + 3; /* argc, argv[0..argc-1], NULL, envp NULL */
    if (sp - words * 8 < stack_low) {
        paging_destroy_user_space(new_phys);
        return -QK_E2BIG;
    }
    u64 sp_frame = (sp - words * 8) & ~0xFULL;

    u64 scratch[EXEC_MAX_ARGS + 3];
    int n = 0;
    scratch[n++] = (u64)argc;
    for (int i = 0; i < argc; i++)
        scratch[n++] = arg_ptrs[i];
    scratch[n++] = 0; /* argv terminator */
    scratch[n++] = 0; /* envp terminator (empty environment) */
    if (space_write(newp, sp_frame, scratch, (size_t)n * sizeof(u64)) != 0) {
        paging_destroy_user_space(new_phys);
        return -QK_EFAULT;
    }

    /* Commit the switch. First install the new page table, then release the
     * old address space (we no longer run on it). */
    u64 old_phys = p->pml4_phys;
    p->pml4 = newp;
    p->pml4_phys = new_phys;
    const char *base = path_basename(path);
    strncpy(p->name, base, sizeof(p->name) - 1);
    p->name[sizeof(p->name) - 1] = '\0';

    sched_set_user_cr3(new_phys);
    sched_set_current_name(base);
    paging_destroy_user_space(old_phys);

    /* Start the new program from a clean register state. */
    memset(tf, 0, sizeof(*tf));
    tf->rip = entry;
    tf->cs = GDT_USER_CODE;
    tf->rflags = 0x202;
    tf->rsp = sp_frame;
    tf->ss = GDT_USER_DATA;
    tf->vector = VEC_SYSCALL;
    tf->error = 0;
    tf->rax = 0;

    return 0;
}

int copy_string_from_user(char *dst, u64 uva, size_t max)
{
    if (!dst || max == 0)
        return -QK_EINVAL;
    for (size_t i = 0; i < max; i++) {
        char c = 0;
        if (copy_from_user(&c, uva + i, 1) != 0)
            return -QK_EFAULT;
        dst[i] = c;
        if (c == '\0')
            return 0;
    }
    dst[max - 1] = '\0';
    return -QK_ENAMETOOLONG;
}

int proc_wait4(int pid, int *raw_status)
{
    int me = proc_current_pid();
    if (me < 0)
        return -QK_ECHILD;

    for (;;) {
        int have_child = 0;
        for (int i = 0; i < MAX_PROCS; i++) {
            if (!procs[i].used || procs[i].parent_pid != me)
                continue;
            if (pid > 0 && procs[i].pid != pid)
                continue;
            have_child = 1;
            if (procs[i].exited) {
                int code = procs[i].exit_code;
                int child = procs[i].pid;
                u64 pml4_phys = procs[i].pml4_phys;
                procs[i].used = 0;
                procs[i].pml4_phys = 0;
                procs[i].pml4 = NULL;
                procs[i].parent_pid = 0;
                if (raw_status)
                    *raw_status = code;
                paging_destroy_user_space(pml4_phys);
                return child;
            }
        }
        if (!have_child)
            return -QK_ECHILD;
        /* The child must run before we can reap it. */
        sched_yield();
    }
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
