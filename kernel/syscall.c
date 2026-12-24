/* SPDX-License-Identifier: GPL-2.0-only */
#include "syscall.h"
#include "cpu.h"
#include "io.h"
#include "proc.h"
#include "console.h"
#include "sched.h"
#include "vfs.h"
#include "types.h"
#include <qiming/syscall.h>

#define MSR_EFER   0xC0000080U
#define MSR_STAR   0xC0000081U
#define MSR_LSTAR  0xC0000082U
#define MSR_SFMASK 0xC0000084U
#define EFER_SCE   (1ULL << 0)

/* Match SFMASK: IF | DF | TF are cleared on SYSCALL entry. */
#define SYSCALL_SFMASK 0x700ULL

extern void syscall_entry(void);

void syscall_init(void)
{
    u64 efer = rdmsr(MSR_EFER);
    wrmsr(MSR_EFER, efer | EFER_SCE);

    /* SYSCALL: CS = STAR[47:32] (0x08), SS = STAR[47:32] + 8 (0x10)
     * SYSRET:  CS = STAR[63:48] + 16 + 3 (0x23), SS = STAR[63:48] + 8 + 3 (0x1B) */
    u64 star = ((u64)GDT_KERNEL_DATA << 48) | ((u64)GDT_KERNEL_CODE << 32);
    wrmsr(MSR_STAR, star);
    wrmsr(MSR_LSTAR, (u64)(uintptr_t)syscall_entry);
    wrmsr(MSR_SFMASK, SYSCALL_SFMASK);
}

/* ---- implemented syscalls ---------------------------------------------- */

static i64 sys_write(u64 fd, u64 ubuf, u64 len)
{
    if (fd != 1 && fd != 2)
        return -QK_EBADF;
    if (len == 0)
        return 0;

    char kbuf[256];
    u64 done = 0;
    while (done < len) {
        size_t chunk = (size_t)MIN((u64)sizeof(kbuf), len - done);
        if (copy_from_user(kbuf, ubuf + done, chunk) != 0)
            return done ? (i64)done : -QK_EFAULT;
        console_write_n(kbuf, chunk);
        done += chunk;
    }
    return (i64)done;
}

static i64 sys_nanosleep(u64 ureq)
{
    struct qk_timespec ts;
    if (copy_from_user(&ts, ureq, sizeof(ts)) != 0)
        return -QK_EFAULT;
    if (ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec >= 1000000000L)
        return -QK_EINVAL;

    u64 ms = (u64)ts.tv_sec * 1000ULL + ((u64)ts.tv_nsec + 999999ULL) / 1000000ULL;
    if (ms == 0)
        return 0;
    sched_sleep_ms(ms);
    return 0;
}

static i64 sys_getpid(void)
{
    int pid = proc_current_pid();
    return pid < 0 ? -QK_ESRCH : pid;
}

static i64 sys_sched_yield(void)
{
    sched_yield();
    return 0;
}

static i64 sys_fork(trap_frame_t *tf)
{
    return proc_fork(tf);
}

static i64 sys_execve(u64 upath, u64 uargv, u64 uenvp, trap_frame_t *tf)
{
    (void)uenvp; /* no environment yet: the new program starts with an empty envp */
    char path[VFS_PATH_MAX];
    int r = copy_string_from_user(path, upath, sizeof(path));
    if (r != 0)
        return r;
    return proc_execve(path, uargv, tf);
}

static i64 sys_wait4(u64 upid, u64 ustatus, u64 options, u64 urusage)
{
    (void)urusage; /* no rusage accounting yet */
    i64 pid = (i64)upid;
    if (options != 0)
        return -QK_EINVAL;
    if (pid != -1 && pid <= 0)
        return -QK_EINVAL;

    int raw = 0;
    int child = proc_wait4((int)pid, &raw);
    if (child < 0)
        return child;

    if (ustatus) {
        int ws;
        if (raw >= 128)
            ws = raw & 0x7f; /* killed by signal */
        else
            ws = (raw & 0xff) << 8; /* normal exit status in bits 8..15 */
        if (copy_to_user(ustatus, &ws, sizeof(ws)) != 0)
            return -QK_EFAULT;
    }
    return child;
}

static void sys_exit(u64 code)
{
    proc_exit_current((int)code);
}

void syscall_dispatch(trap_frame_t *tf)
{
    /* Only ring 3 may issue system calls. */
    if ((tf->cs & 3) != 3) {
        tf->rax = (u64)-QK_EINVAL;
        return;
    }
    if (proc_current_pid() < 0) {
        tf->rax = (u64)-QK_ESRCH;
        return;
    }

    u64 nr = tf->rax;
    u64 a1 = tf->rdi, a2 = tf->rsi, a3 = tf->rdx, a4 = tf->r10;
    i64 ret;

    switch (nr) {
    case QK_SYS_write:
        ret = sys_write(a1, a2, a3);
        break;
    case QK_SYS_fork:
        ret = sys_fork(tf);
        break;
    case QK_SYS_execve:
        ret = sys_execve(a1, a2, a3, tf);
        break;
    case QK_SYS_wait4:
        ret = sys_wait4(a1, a2, a3, a4);
        break;
    case QK_SYS_exit:
        sys_exit(a1);
        ret = 0; /* not reached */
        break;
    case QK_SYS_getpid:
        ret = sys_getpid();
        break;
    case QK_SYS_nanosleep:
        ret = sys_nanosleep(a1);
        break;
    case QK_SYS_sched_yield:
        ret = sys_sched_yield();
        break;
    default:
        ret = -QK_ENOSYS;
        break;
    }
    tf->rax = (u64)ret;
}
