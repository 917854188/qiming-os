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
#include "pipe.h"
#include "sock.h"
#include "printf.h"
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
    int term_signal;      /* >0 when the process was killed by a signal */
    u64 pending_signals; /* bit mask of queued signals (bit = signal number) */
    u64 sig_handlers[32]; /* installed handler (0 DFL, 1 IGN, else user VA) */
    u64 sig_frame;        /* user address of the active handler frame, or 0 */
    u32 stopped;          /* 1 while stopped by SIGSTOP/SIGTSTP */
    int stop_signal;      /* signal that stopped the process */
    int stop_report;      /* stop not yet reported to the parent */
    int cont_report;      /* continued but not yet reported (QK_WCONTINUED) */
    char name[24];
    u32 uid; /* numeric user id (0 = root) */
    u32 gid; /* numeric group id (0 = root) */
    struct qk_file fds[PROC_MAX_FDS];
    struct vfs_node *cwd;
    u64 brk_start; /* initial program break (end of the loaded image) */
    u64 brk_cur;   /* current program break */
    struct qk_vma vmas[PROC_MAX_VMAS]; /* anonymous mmap() regions */
};

static struct proc procs[MAX_PROCS];
static int next_pid = 1;

static struct proc *proc_current(void);
static const char *path_basename(const char *path);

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

/* Fresh processes start with stdin/stdout/stderr on the console. */
static void init_console_fds(struct proc *p)
{
    memset(p->fds, 0, sizeof(p->fds));
    for (int fd = 0; fd < 3; fd++) {
        p->fds[fd].used = 1;
        p->fds[fd].console = 1;
        p->fds[fd].flags = (fd == 0) ? QK_O_RDONLY : QK_O_WRONLY;
    }
}

/* Drop every descriptor of `p`, releasing pipe end references. */
static void release_fds(struct proc *p)
{
    for (int fd = 0; fd < PROC_MAX_FDS; fd++) {
        struct qk_file *f = &p->fds[fd];
        if (!f->used)
            continue;
        if (f->pipe) {
            if ((f->flags & QK_O_ACCMODE) == QK_O_WRONLY)
                pipe_release_write(f->pipe);
            else
                pipe_release_read(f->pipe);
        }
        if (f->sock)
            sock_release(f->sock);
    }
    memset(p->fds, 0, sizeof(p->fds));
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

/* Build the initial user stack for `newp`: argument strings are written at
 * the top of the stack, then the frame [argc][argv[0..argc-1]][NULL][envp NULL]
 * is placed below them and the final RSP is 16-byte aligned. */
static int build_argv_stack(u64 *newp, const char *const *args, int argc, u64 *sp_out)
{
    if (argc < 0 || argc > EXEC_MAX_ARGS)
        return -QK_E2BIG;
    u64 stack_low = USER_STACK_TOP_ADDR - (u64)USER_STACK_PAGES * PAGE_SIZE;
    u64 sp = USER_STACK_TOP_ADDR;
    u64 arg_ptrs[EXEC_MAX_ARGS];
    for (int i = argc - 1; i >= 0; i--) {
        size_t len = strlen(args[i]) + 1;
        if (sp - len < stack_low)
            return -QK_E2BIG;
        sp -= len;
        int r = space_write(newp, sp, args[i], len);
        if (r != 0)
            return r;
        arg_ptrs[i] = sp;
    }

    u64 words = (u64)argc + 3; /* argc, argv[0..argc-1], NULL, envp NULL */
    if (sp - words * 8 < stack_low)
        return -QK_E2BIG;
    u64 sp_frame = (sp - words * 8) & ~0xFULL;

    u64 scratch[EXEC_MAX_ARGS + 3];
    int n = 0;
    scratch[n++] = (u64)argc;
    for (int i = 0; i < argc; i++)
        scratch[n++] = arg_ptrs[i];
    scratch[n++] = 0; /* argv terminator */
    scratch[n++] = 0; /* envp terminator (empty environment) */
    int r = space_write(newp, sp_frame, scratch, (size_t)n * sizeof(u64));
    if (r != 0)
        return r;
    *sp_out = sp_frame;
    return 0;
}

static int spawn_image_argv(const u8 *image, u64 size, const char *name,
                            const char *const *argv, int argc)
{
    u64 flags = irq_save();

    if (argc > EXEC_MAX_ARGS) {
        irq_restore(flags);
        return -1;
    }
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
    u64 img_end = elf_image_end(image, size);
    if (img_end == 0 || img_end > USER_HEAP_LIMIT) {
        paging_destroy_user_space(pml4_phys);
        irq_restore(flags);
        return -1;
    }

    if (map_user_stack(pml4) != 0) {
        paging_destroy_user_space(pml4_phys);
        irq_restore(flags);
        return -1;
    }

    const char *args[EXEC_MAX_ARGS];
    int nargs = argc;
    if (nargs == 0) {
        args[0] = name;
        nargs = 1;
    } else {
        for (int i = 0; i < nargs; i++)
            args[i] = argv[i];
    }
    u64 user_sp = 0;
    int sr = build_argv_stack(pml4, args, nargs, &user_sp);
    if (sr != 0) {
        paging_destroy_user_space(pml4_phys);
        irq_restore(flags);
        return -1;
    }

    int pid = next_pid++;
    int tid = sched_create_user(name, entry, user_sp, pml4_phys);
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
    procs[idx].pending_signals = 0;
    procs[idx].term_signal = 0;
    procs[idx].uid = 0;
    procs[idx].gid = 0;
    memset(procs[idx].sig_handlers, 0, sizeof(procs[idx].sig_handlers));
    procs[idx].sig_frame = 0;
    procs[idx].stopped = 0;
    procs[idx].stop_signal = 0;
    procs[idx].stop_report = 0;
    procs[idx].cont_report = 0;
    init_console_fds(&procs[idx]);
    procs[idx].cwd = vfs_root();
    procs[idx].brk_start = img_end;
    procs[idx].brk_cur = img_end;
    memset(procs[idx].vmas, 0, sizeof(procs[idx].vmas));
    strncpy(procs[idx].name, name, sizeof(procs[idx].name) - 1);
    procs[idx].name[sizeof(procs[idx].name) - 1] = '\0';

    irq_restore(flags);
    return pid;
}

static int spawn_image(const u8 *image, u64 size, const char *name)
{
    return spawn_image_argv(image, size, name, NULL, 0);
}

int proc_spawn_image(const u8 *image, u64 size)
{
    return spawn_image(image, size, "init");
}

int proc_spawn_path_argv(const char *path, const char *const *argv, int argc)
{
    struct vfs_node *node = vfs_lookup(path);
    u64 size = 0;
    const u8 *image = vfs_file_data(node, &size);
    if (!image || size == 0)
        return -1;
    const char *base = path_basename(path);
    return spawn_image_argv(image, size, base, argv, argc);
}

int proc_spawn_path(const char *path)
{
    return proc_spawn_path_argv(path, NULL, 0);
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

    /* Copy the anonymous mmap() regions (the heap lies below the stack and
     * was already copied by the loop above). */
    for (int v = 0; v < PROC_MAX_VMAS; v++) {
        struct qk_vma *vma = &parent->vmas[v];
        if (!vma->used || vma->len == 0)
            continue;
        for (u64 va = vma->start; va < vma->start + vma->len; va += PAGE_SIZE) {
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
    procs[idx].pending_signals = 0;
    procs[idx].term_signal = 0;
    procs[idx].uid = parent->uid;
    procs[idx].gid = parent->gid;
    memcpy(procs[idx].sig_handlers, parent->sig_handlers,
           sizeof(procs[idx].sig_handlers));
    procs[idx].sig_frame = parent->sig_frame;
    procs[idx].stopped = 0;
    procs[idx].stop_signal = 0;
    procs[idx].stop_report = 0;
    procs[idx].cont_report = 0;
    strncpy(procs[idx].name, parent->name, sizeof(procs[idx].name) - 1);
    procs[idx].name[sizeof(procs[idx].name) - 1] = '\0';
    /* The child inherits the open file table and current directory; offsets
     * are independent copies.  Pipe ends are shared descriptions, so each
     * inherited end adds a reference. */
    memcpy(procs[idx].fds, parent->fds, sizeof(procs[idx].fds));
    for (int fd = 0; fd < PROC_MAX_FDS; fd++) {
        if (!procs[idx].fds[fd].used || !procs[idx].fds[fd].pipe)
            continue;
        if ((procs[idx].fds[fd].flags & QK_O_ACCMODE) == QK_O_WRONLY)
            pipe_retain_write(procs[idx].fds[fd].pipe);
        else
            pipe_retain_read(procs[idx].fds[fd].pipe);
    }
    for (int fd = 0; fd < PROC_MAX_FDS; fd++) {
        if (procs[idx].fds[fd].used && procs[idx].fds[fd].sock)
            sock_retain(procs[idx].fds[fd].sock);
    }
    procs[idx].cwd = parent->cwd ? parent->cwd : vfs_root();
    procs[idx].brk_start = parent->brk_start;
    procs[idx].brk_cur = parent->brk_cur;
    memcpy(procs[idx].vmas, parent->vmas, sizeof(procs[idx].vmas));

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

    struct vfs_node *node = vfs_lookup_from(p->cwd, path);
    if (!node)
        return -QK_ENOENT;
    if (node->type != VFS_TYPE_FILE)
        return -QK_EACCES;
    if (!vfs_access_node(node, p->uid, p->gid, VFS_ACCESS_X))
        return -QK_EACCES;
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
    u64 new_end = elf_image_end(image, size);
    if (new_end == 0 || new_end > USER_HEAP_LIMIT) {
        paging_destroy_user_space(new_phys);
        return -QK_EINVAL;
    }
    if (map_user_stack(newp) != 0) {
        paging_destroy_user_space(new_phys);
        return -QK_ENOMEM;
    }

    /* Argument strings and the initial stack frame ([argc][argv...][NULL]
     * [envp NULL]) are laid out at the top of the new user stack. */
    const char *argp[EXEC_MAX_ARGS];
    for (int i = 0; i < argc; i++)
        argp[i] = args[i];
    u64 sp_frame = 0;
    int sr = build_argv_stack(newp, argp, argc, &sp_frame);
    if (sr != 0) {
        paging_destroy_user_space(new_phys);
        return sr;
    }

    /* Commit the switch. First install the new page table, then release the
     * old address space (we no longer run on it). */
    u64 old_phys = p->pml4_phys;
    p->pml4 = newp;
    p->pml4_phys = new_phys;
    const char *base = path_basename(path);
    strncpy(p->name, base, sizeof(p->name) - 1);
    p->name[sizeof(p->name) - 1] = '\0';
    /* The new image gets a fresh heap at the end of its highest segment and
     * no anonymous mappings; the old ones die with the old address space. */
    p->brk_start = new_end;
    p->brk_cur = new_end;
    memset(p->vmas, 0, sizeof(p->vmas));
    /* Signal dispositions reset to the default on execve(). */
    memset(p->sig_handlers, 0, sizeof(p->sig_handlers));
    p->sig_frame = 0;
    p->pending_signals = 0;
    p->stopped = 0;
    p->stop_report = 0;
    p->cont_report = 0;
    /* setuid/setgid bits on the new image apply after a successful exec. */
    if (node->mode & QK_S_ISUID)
        p->uid = node->uid;
    if (node->mode & QK_S_ISGID)
        p->gid = node->gid;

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

/* ---- heap (brk) and anonymous mappings -------------------------------- */

/* Free the user page at `va` if it is mapped. */
static void unmap_user_page(struct proc *p, u64 va)
{
    u64 fl = 0;
    u64 pa = paging_translate_ex(p->pml4, va, &fl);
    if (!pa || !(fl & PTE_USER))
        return;
    paging_unmap(p->pml4, va);
    pmm_free_frame(pa & ~(PAGE_SIZE - 1));
}

/* Allocate a zeroed writable user page at `va`, which must be unmapped. */
static int map_zero_page(struct proc *p, u64 va)
{
    if (paging_translate(p->pml4, va) != 0)
        return -1;
    u64 pa = pmm_alloc_frame();
    if (!pa)
        return -1;
    memset((void *)phys_to_virt(pa), 0, PAGE_SIZE);
    if (!paging_map(p->pml4, va, pa, PTE_USER | PTE_RW)) {
        pmm_free_frame(pa);
        return -1;
    }
    return 0;
}

i64 proc_brk(u64 addr)
{
    struct proc *p = proc_current();
    if (!p)
        return -QK_ENOMEM;
    if (addr == 0)
        return (i64)p->brk_cur;
    if (addr < p->brk_start || addr > USER_HEAP_LIMIT)
        return -QK_ENOMEM;

    u64 old = p->brk_cur;
    if (addr > old) {
        u64 first = ALIGN_UP(old, PAGE_SIZE);
        for (u64 va = first; va < addr; va += PAGE_SIZE) {
            if (map_zero_page(p, va) != 0) {
                for (u64 rb = first; rb < va; rb += PAGE_SIZE)
                    unmap_user_page(p, rb);
                return -QK_ENOMEM;
            }
        }
    } else if (addr < old) {
        for (u64 va = ALIGN_UP(addr, PAGE_SIZE); va < ALIGN_UP(old, PAGE_SIZE); va += PAGE_SIZE)
            unmap_user_page(p, va);
    }
    p->brk_cur = addr;
    return (i64)addr;
}

static u64 vma_end(const struct qk_vma *v)
{
    return v->start + v->len;
}

static bool vma_range_free(struct proc *p, u64 start, u64 len)
{
    u64 end = start + len;
    for (int i = 0; i < PROC_MAX_VMAS; i++) {
        if (!p->vmas[i].used)
            continue;
        if (start < vma_end(&p->vmas[i]) && end > p->vmas[i].start)
            return false;
    }
    return true;
}

i64 proc_mmap(u64 addr, u64 len, u64 prot, u64 flags, i64 fd, u64 offset)
{
    struct proc *p = proc_current();
    if (!p)
        return -QK_ENOMEM;
    if (len == 0)
        return -QK_EINVAL;
    if (prot & ~(u64)(QK_PROT_READ | QK_PROT_WRITE))
        return -QK_EINVAL;
    if (!(flags & QK_MAP_ANONYMOUS) || (flags & QK_MAP_SHARED))
        return -QK_EINVAL;
    if (flags & ~(u64)(QK_MAP_ANONYMOUS | QK_MAP_PRIVATE | QK_MAP_FIXED))
        return -QK_EINVAL;
    if (fd != -1 || offset != 0)
        return -QK_EINVAL;
    if (len > USER_MMAP_LIMIT - USER_MMAP_BASE)
        return -QK_ENOMEM;

    u64 pages = ALIGN_UP(len, PAGE_SIZE);
    int slot = -1;
    for (int i = 0; i < PROC_MAX_VMAS; i++) {
        if (!p->vmas[i].used) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return -QK_ENOMEM;

    u64 start;
    if (flags & QK_MAP_FIXED) {
        if ((addr & (PAGE_SIZE - 1)) != 0 || addr < USER_MMAP_BASE ||
            addr > USER_MMAP_LIMIT - pages)
            return -QK_EINVAL;
        if (!vma_range_free(p, addr, pages))
            return -QK_ENOMEM;
        start = addr;
    } else {
        /* First-fit gap search: push the candidate past any overlapping VMA
         * until it clears all of them. */
        start = USER_MMAP_BASE;
        for (;;) {
            bool moved = false;
            for (int i = 0; i < PROC_MAX_VMAS; i++) {
                struct qk_vma *v = &p->vmas[i];
                if (!v->used)
                    continue;
                if (start < vma_end(v) && start + pages > v->start) {
                    start = ALIGN_UP(vma_end(v), PAGE_SIZE);
                    moved = true;
                }
            }
            if (!moved)
                break;
        }
        if (start > USER_MMAP_LIMIT - pages)
            return -QK_ENOMEM;
    }

    for (u64 va = start; va < start + pages; va += PAGE_SIZE) {
        if (map_zero_page(p, va) != 0) {
            for (u64 rb = start; rb < va; rb += PAGE_SIZE)
                unmap_user_page(p, rb);
            return -QK_ENOMEM;
        }
    }
    p->vmas[slot].start = start;
    p->vmas[slot].len = pages;
    p->vmas[slot].used = 1;
    p->vmas[slot].pad = (u32)prot;
    return (i64)start;
}

i64 proc_munmap(u64 addr, u64 len)
{
    struct proc *p = proc_current();
    if (!p)
        return -QK_ENOMEM;
    if (len == 0 || (addr & (PAGE_SIZE - 1)) != 0)
        return -QK_EINVAL;
    if (addr < USER_MMAP_BASE || addr > USER_MMAP_LIMIT)
        return -QK_EINVAL;
    u64 pages = ALIGN_UP(len, PAGE_SIZE);
    if (pages > USER_MMAP_LIMIT - addr)
        return -QK_EINVAL;
    u64 end = addr + pages;

    /* Every VMA strictly containing the range would need a second slot for
     * its tail; make sure enough free slots exist before changing anything. */
    int splits = 0, free_slots = 0;
    for (int i = 0; i < PROC_MAX_VMAS; i++) {
        struct qk_vma *v = &p->vmas[i];
        if (!v->used)
            free_slots++;
        else if (addr > v->start && end < vma_end(v))
            splits++;
    }
    if (splits > free_slots)
        return -QK_ENOMEM;

    for (int i = 0; i < PROC_MAX_VMAS; i++) {
        struct qk_vma *v = &p->vmas[i];
        if (!v->used)
            continue;
        u64 vs = v->start, ve = vma_end(v);
        if (ve <= addr || vs >= end)
            continue;
        u64 lo = MAX(vs, addr), hi = MIN(ve, end);
        for (u64 va = lo; va < hi; va += PAGE_SIZE)
            unmap_user_page(p, va);
        if (lo == vs && hi == ve) {
            v->used = 0;
            v->start = 0;
            v->len = 0;
            v->pad = 0;
        } else if (lo == vs) {
            v->start = hi; /* trim the head */
            v->len = ve - hi;
        } else if (hi == ve) {
            v->len = lo - vs; /* trim the tail */
        } else {
            /* Split: [vs, lo) stays here, [hi, ve) starts a new entry. */
            int slot = -1;
            for (int j = 0; j < PROC_MAX_VMAS; j++) {
                if (!p->vmas[j].used) {
                    slot = j;
                    break;
                }
            }
            if (slot < 0)
                return -QK_ENOMEM; /* pre-checked above */
            v->len = lo - vs;
            p->vmas[slot].start = hi;
            p->vmas[slot].len = ve - hi;
            p->vmas[slot].used = 1;
            p->vmas[slot].pad = v->pad;
        }
    }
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

static void notify_parent_sigchld(struct proc *p)
{
    if (p->parent_pid <= 0)
        return;
    for (int i = 0; i < MAX_PROCS; i++) {
        if (procs[i].used && procs[i].pid == p->parent_pid && !procs[i].exited) {
            procs[i].pending_signals |= 1ULL << QK_SIGCHLD;
            break;
        }
    }
}

static void reap_proc_slot(struct proc *p)
{
    u64 pml4_phys = p->pml4_phys;
    p->used = 0;
    p->pml4_phys = 0;
    p->pml4 = NULL;
    p->parent_pid = 0;
    p->pending_signals = 0;
    p->term_signal = 0;
    memset(p->sig_handlers, 0, sizeof(p->sig_handlers));
    p->sig_frame = 0;
    p->stopped = 0;
    p->stop_signal = 0;
    p->stop_report = 0;
    p->cont_report = 0;
    memset(p->fds, 0, sizeof(p->fds));
    p->cwd = NULL;
    p->brk_start = 0;
    p->brk_cur = 0;
    memset(p->vmas, 0, sizeof(p->vmas));
    paging_destroy_user_space(pml4_phys);
}

int proc_wait4(int pid, int *raw_status, int options)
{
    int me = proc_current_pid();
    if (me < 0)
        return -QK_ECHILD;

    for (;;) {
        int have_child = 0;
        for (int i = 0; i < MAX_PROCS; i++) {
            struct proc *p = &procs[i];
            if (!p->used || p->parent_pid != me)
                continue;
            if (pid > 0 && p->pid != pid)
                continue;
            have_child = 1;
            if (p->exited) {
                int child = p->pid;
                int raw = p->term_signal > 0 ? 256 + p->term_signal
                                             : p->exit_code;
                reap_proc_slot(p);
                if (raw_status)
                    *raw_status = raw;
                return child;
            }
            if ((options & QK_WUNTRACED) && p->stopped && p->stop_report) {
                p->stop_report = 0;
                if (raw_status)
                    *raw_status = -(int)(((p->stop_signal & 0xff) << 8) | 0x7f);
                return p->pid;
            }
            if ((options & QK_WCONTINUED) && p->cont_report) {
                p->cont_report = 0;
                if (raw_status)
                    *raw_status = -131071;
                return p->pid;
            }
        }
        if (!have_child)
            return -QK_ECHILD;
        if (options & QK_WNOHANG)
            return 0;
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

int proc_kill(int pid, int sig)
{
    if (pid <= 0 || sig < 0 || sig > 31)
        return -QK_EINVAL;

    u64 flags = irq_save();
    for (int i = 0; i < MAX_PROCS; i++) {
        struct proc *p = &procs[i];
        if (!p->used || p->pid != pid || p->exited)
            continue;
        if (sig == 0) {
            irq_restore(flags);
            return 0;
        }
        if (sig == QK_SIGCONT) {
            p->pending_signals &=
                ~((1ULL << QK_SIGSTOP) | (1ULL << QK_SIGTSTP));
            if (p->stopped) {
                p->stopped = 0;
                p->stop_report = 0;
                p->cont_report = 1;
                notify_parent_sigchld(p);
            }
        }
        if (sig == QK_SIGKILL) {
            /* A fatal signal must also wake a stopped process. */
            p->stopped = 0;
            p->stop_report = 0;
        }
        p->pending_signals |= 1ULL << sig;
        irq_restore(flags);
        return 0;
    }
    irq_restore(flags);
    return -QK_ESRCH;
}

/* User context pushed on the user stack when a signal handler is entered.
 * The handler runs with its signal number in RDI and returns into a small
 * trampoline placed above the frame that executes sigreturn (syscall 31). */
struct sigframe {
    u64 r15, r14, r13, r12, r11, r10, r9, r8;
    u64 rdi, rsi, rbp, rbx, rdx, rcx, rax;
    u64 rip, rflags, rsp;
};

#define SIGFRAME_RESERVE 256u /* bytes reserved below the interrupted RSP */
#define SIGFRAME_STUB_OFF 176u /* frame (168 bytes) rounded up to 16 */

int proc_sigaction(int sig, const struct qk_sigaction *act,
                   struct qk_sigaction *old)
{
    struct proc *p = proc_current();
    if (!p)
        return -QK_EPERM;
    if (sig < 1 || sig > 31 || sig == QK_SIGKILL || sig == QK_SIGSTOP)
        return -QK_EINVAL;
    if (old) {
        old->sa_handler = p->sig_handlers[sig];
        old->sa_flags = 0;
        old->sa_restorer = 0;
    }
    if (act) {
        u64 h = act->sa_handler;
        if (h != QK_SIG_DFL && h != QK_SIG_IGN &&
            (h < USER_IMAGE_MIN_ADDR || h >= USER_ADDR_LIMIT))
            return -QK_EINVAL;
        p->sig_handlers[sig] = h;
    }
    return 0;
}

i64 proc_sigreturn(trap_frame_t *tf)
{
    struct proc *p = proc_current();
    if (!p || p->sig_frame == 0)
        return -QK_EINVAL;
    struct sigframe f;
    if (copy_from_user(&f, p->sig_frame, sizeof(f)) != 0)
        return -QK_EFAULT;
    p->sig_frame = 0;
    tf->r15 = f.r15;
    tf->r14 = f.r14;
    tf->r13 = f.r13;
    tf->r12 = f.r12;
    tf->r11 = f.r11;
    tf->r10 = f.r10;
    tf->r9 = f.r9;
    tf->r8 = f.r8;
    tf->rdi = f.rdi;
    tf->rsi = f.rsi;
    tf->rbp = f.rbp;
    tf->rbx = f.rbx;
    tf->rdx = f.rdx;
    tf->rcx = f.rcx;
    tf->rax = f.rax;
    tf->rip = f.rip;
    tf->rflags = f.rflags;
    tf->rsp = f.rsp;
    return (i64)f.rax;
}

void proc_check_signals(trap_frame_t *tf)
{
    struct proc *p = proc_current();
    if (!p || !p->pending_signals)
        return;

    for (;;) {
        u64 pend = p->pending_signals;
        if (!pend)
            return;
        int sig = 0;
        for (int s = 1; s <= 31; s++) {
            if (pend & (1ULL << s)) {
                sig = s;
                break;
            }
        }
        if (sig == 0) {
            p->pending_signals = 0;
            return;
        }
        u64 handler = p->sig_handlers[sig];
        if (sig == QK_SIGSTOP || sig == QK_SIGTSTP) {
            /* Default action is to stop; SIGSTOP can never be ignored or
             * caught, while a SIGTSTP handler (or QK_SIG_IGN) is honoured. */
            if (sig == QK_SIGSTOP || handler == QK_SIG_DFL) {
                p->pending_signals &= ~(1ULL << sig);
                p->stopped = 1;
                p->stop_signal = sig;
                p->stop_report = 1;
                p->cont_report = 0;
                notify_parent_sigchld(p);
                while (p->stopped)
                    sched_sleep_ticks(1);
                continue;
            }
        }
        if (sig == QK_SIGCONT) {
            p->pending_signals &= ~(1ULL << sig);
            p->pending_signals &=
                ~((1ULL << QK_SIGSTOP) | (1ULL << QK_SIGTSTP));
            if (p->stopped) {
                p->stopped = 0;
                p->stop_report = 0;
                p->cont_report = 1;
                notify_parent_sigchld(p);
            }
            continue;
        }
        if (handler == QK_SIG_IGN ||
            (sig == QK_SIGCHLD && handler == QK_SIG_DFL)) {
            p->pending_signals &= ~(1ULL << sig);
            continue;
        }
        if (handler == QK_SIG_DFL) {
            p->pending_signals = 0;
            kprintf("[signal] pid %d (%s): killed by signal %d (status %d)\n",
                    p->pid, p->name, sig, 128 + sig);
            proc_exit_signal(sig);
        }
        /* One handler frame at a time: a signal that arrives while a handler
         * is active stays pending until sigreturn(). */
        if (p->sig_frame != 0)
            return;

        struct sigframe f;
        f.r15 = tf->r15;
        f.r14 = tf->r14;
        f.r13 = tf->r13;
        f.r12 = tf->r12;
        f.r11 = tf->r11;
        f.r10 = tf->r10;
        f.r9 = tf->r9;
        f.r8 = tf->r8;
        f.rdi = tf->rdi;
        f.rsi = tf->rsi;
        f.rbp = tf->rbp;
        f.rbx = tf->rbx;
        f.rdx = tf->rdx;
        f.rcx = tf->rcx;
        f.rax = tf->rax;
        f.rip = tf->rip;
        f.rflags = tf->rflags;
        f.rsp = tf->rsp;
        static const u8 stub[9] = {
            0x48, 0xc7, 0xc0, 0x1f, 0x00, 0x00, 0x00, /* mov $31, %rax */
            0x0f, 0x05                                /* syscall */
        };
        u64 frame_addr = 0;
        u64 stub_addr = 0;
        u64 ret_slot = 0;
        int ok = 0;
        if (tf->rsp > SIGFRAME_RESERVE && tf->rsp < USER_ADDR_LIMIT) {
            frame_addr = (tf->rsp - SIGFRAME_RESERVE) & ~0xFULL;
            stub_addr = frame_addr + SIGFRAME_STUB_OFF;
            ret_slot = stub_addr + 24; /* %rsp == 8 (mod 16) at handler entry */
            ok = copy_to_user(frame_addr, &f, sizeof(f)) == 0 &&
                 copy_to_user(stub_addr, stub, sizeof(stub)) == 0 &&
                 copy_to_user(ret_slot, &stub_addr, sizeof(stub_addr)) == 0;
        }
        if (!ok) {
            p->pending_signals = 0;
            kprintf("[signal] pid %d (%s): bad user stack for signal %d\n",
                    p->pid, p->name, sig);
            proc_exit_signal(sig);
        }
        p->pending_signals &= ~(1ULL << sig);
        p->sig_frame = frame_addr;
        tf->rip = handler;
        tf->rdi = (u64)sig;
        tf->rsp = ret_slot;
        tf->rflags &= ~0x100ULL; /* no single-step inside the handler */
        return;
    }
}

void proc_exit_current(int status)
{
    struct proc *p = proc_current();
    int orphaned = 0;
    if (p) {
        p->exit_code = status;
        p->exited = 1;
        p->stopped = 0;
        p->stop_report = 0;
        p->cont_report = 0;
        /* Queue SIGCHLD on the parent (ignored by default, but the bit is
         * tracked if handlers are added later).  A child whose parent is
         * already gone (a reparented background job) is reaped immediately
         * because nobody would ever call wait4() for it. */
        if (p->parent_pid > 0) {
            int alive = 0;
            for (int i = 0; i < MAX_PROCS; i++) {
                if (procs[i].used && procs[i].pid == p->parent_pid && !procs[i].exited) {
                    procs[i].pending_signals |= 1ULL << QK_SIGCHLD;
                    alive = 1;
                    break;
                }
            }
            if (!alive)
                orphaned = 1;
        }
        /* Release open files (and pipe end references) at exit time so that
         * a reader sees EOF even before the parent reaps the zombie. */
        release_fds(p);
    }
    /* Leave the dying address space before the scheduler reaps the thread;
     * the scheduler switches CR3/TSS on the next context switch. */
    write_cr3(paging_kernel_pml4_phys());
    if (p && orphaned)
        reap_proc_slot(p);
    syscall_do_exit();
}

void proc_exit_signal(int sig)
{
    struct proc *p = proc_current();
    if (p)
        p->term_signal = sig;
    proc_exit_current(128 + sig);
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
            int code = p->term_signal > 0 ? 128 + p->term_signal
                                          : p->exit_code;
            reap_proc_slot(p);
            if (status)
                *status = code;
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

/* ---- per-process file table and current directory --------------------- */

struct qk_file *proc_fd_get_any(int fd)
{
    struct proc *p = proc_current();
    if (!p || fd < 0 || fd >= PROC_MAX_FDS)
        return NULL;
    return p->fds[fd].used ? &p->fds[fd] : NULL;
}

struct qk_file *proc_fd_get(int fd)
{
    if (fd < 3)
        return NULL;
    return proc_fd_get_any(fd);
}

int proc_fd_alloc(struct vfs_node *node, u32 flags)
{
    struct proc *p = proc_current();
    if (!p)
        return -QK_EPERM;
    for (int fd = 3; fd < PROC_MAX_FDS; fd++) {
        if (!p->fds[fd].used) {
            memset(&p->fds[fd], 0, sizeof(p->fds[fd]));
            p->fds[fd].node = node;
            p->fds[fd].offset = 0;
            p->fds[fd].flags = flags;
            p->fds[fd].used = 1;
            return fd;
        }
    }
    return -QK_EMFILE;
}

int proc_fd_alloc_pipe(struct qk_pipe *pipe, u32 flags)
{
    struct proc *p = proc_current();
    if (!p)
        return -QK_EPERM;
    for (int fd = 3; fd < PROC_MAX_FDS; fd++) {
        if (!p->fds[fd].used) {
            memset(&p->fds[fd], 0, sizeof(p->fds[fd]));
            p->fds[fd].pipe = pipe;
            p->fds[fd].flags = flags;
            p->fds[fd].used = 1;
            return fd;
        }
    }
    return -QK_EMFILE;
}

int proc_fd_alloc_sock(struct qk_sock *sock, u32 flags)
{
    struct proc *p = proc_current();
    if (!p)
        return -QK_EPERM;
    for (int fd = 3; fd < PROC_MAX_FDS; fd++) {
        if (!p->fds[fd].used) {
            memset(&p->fds[fd], 0, sizeof(p->fds[fd]));
            p->fds[fd].sock = sock;
            p->fds[fd].flags = flags;
            p->fds[fd].used = 1;
            return fd;
        }
    }
    return -QK_EMFILE;
}

static void close_fd_entry(struct qk_file *f)
{
    if (!f->used)
        return;
    if (f->pipe) {
        if ((f->flags & QK_O_ACCMODE) == QK_O_WRONLY)
            pipe_release_write(f->pipe);
        else
            pipe_release_read(f->pipe);
    }
    if (f->sock)
        sock_release(f->sock);
    memset(f, 0, sizeof(*f));
}

int proc_fd_close(int fd)
{
    struct proc *p = proc_current();
    if (!p || fd < 0 || fd >= PROC_MAX_FDS || !p->fds[fd].used)
        return -QK_EBADF;
    close_fd_entry(&p->fds[fd]);
    return 0;
}

int proc_dup2(int oldfd, int newfd)
{
    struct proc *p = proc_current();
    if (!p || oldfd < 0 || oldfd >= PROC_MAX_FDS || newfd < 0 || newfd >= PROC_MAX_FDS)
        return -QK_EBADF;
    struct qk_file *old = proc_fd_get_any(oldfd);
    if (!old)
        return -QK_EBADF;
    if (oldfd == newfd)
        return newfd;
    if (p->fds[newfd].used)
        close_fd_entry(&p->fds[newfd]);
    p->fds[newfd] = *old;
    p->fds[newfd].used = 1;
    if (p->fds[newfd].pipe) {
        if ((p->fds[newfd].flags & QK_O_ACCMODE) == QK_O_WRONLY)
            pipe_retain_write(p->fds[newfd].pipe);
        else
            pipe_retain_read(p->fds[newfd].pipe);
    }
    if (p->fds[newfd].sock)
        sock_retain(p->fds[newfd].sock);
    return newfd;
}

struct vfs_node *proc_cwd(void)
{
    struct proc *p = proc_current();
    return p ? p->cwd : NULL;
}

void proc_set_cwd(struct vfs_node *node)
{
    struct proc *p = proc_current();
    if (p)
        p->cwd = node;
}

u32 proc_current_uid(void)
{
    struct proc *p = proc_current();
    return p ? p->uid : 0;
}

u32 proc_current_gid(void)
{
    struct proc *p = proc_current();
    return p ? p->gid : 0;
}

int proc_set_uid(u32 uid)
{
    struct proc *p = proc_current();
    if (!p)
        return -QK_EPERM;
    if (p->uid != 0 && uid != p->uid)
        return -QK_EPERM;
    p->uid = uid;
    return 0;
}

int proc_set_gid(u32 gid)
{
    struct proc *p = proc_current();
    if (!p)
        return -QK_EPERM;
    if (p->uid != 0 && gid != p->gid)
        return -QK_EPERM;
    p->gid = gid;
    return 0;
}
