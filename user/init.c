/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Minimal ring-3 init program for QimingOS.
 *
 * It is loaded from the ramfs (/sbin/init) by the kernel at boot and only
 * uses the UAPI and raw `syscall` instructions (no libc).  It exercises the
 * process syscalls end to end:
 *
 *   fork()                          -> child exits with status 42, parent reaps it
 *   fork() + execve("/bin/hello")   -> child replaced by another program
 *   pipe() + fork() + dup2() + execve("/bin/echo")
 *                                   -> child writes into the pipe, parent reads it
 *   wait4()                         -> receives the encoded child status
 *   getpid(), write(), nanosleep(), sched_yield(), exit()
 */
#include <qiming/syscall.h>

static inline long syscall3(long nr, long a, long b, long c)
{
    long ret;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(nr), "D"(a), "S"(b), "d"(c)
                     : "rcx", "r11", "memory");
    return ret;
}

static inline long syscall4(long nr, long a, long b, long c, long d)
{
    long ret;
    register long r10 __asm__("r10") = d;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(nr), "D"(a), "S"(b), "d"(c), "r"(r10)
                     : "rcx", "r11", "memory");
    return ret;
}

static long write_str(const char *s)
{
    long n = 0;
    while (s[n])
        n++;
    return syscall3(QK_SYS_write, 1, (long)s, n);
}

static void write_u64(unsigned long v)
{
    char buf[24];
    int i = 0;
    if (v == 0)
        buf[i++] = '0';
    while (v > 0) {
        buf[i++] = (char)('0' + (v % 10));
        v /= 10;
    }
    char out[24];
    int j = 0;
    while (i > 0)
        out[j++] = buf[--i];
    syscall3(QK_SYS_write, 1, (long)out, j);
}

static void write_num(long v)
{
    if (v < 0) {
        write_str("-");
        write_u64((unsigned long)(-v));
    } else {
        write_u64((unsigned long)v);
    }
}

/* Entry from the kernel: RSP points at [argc][argv[0]..argv[argc-1]][NULL]. */
void qk_start(long *sp)
{
    long argc = sp[0];
    char **argv = (char **)(sp + 1);
    (void)argc;
    (void)argv;

    write_str("init: hello from ring 3\n");

    write_str("init: getpid -> ");
    write_num(syscall3(QK_SYS_getpid, 0, 0, 0));
    write_str("\n");

    /* 1. fork(): the child exits with status 42, the parent waits for it. */
    long pid = syscall3(QK_SYS_fork, 0, 0, 0);
    if (pid < 0) {
        write_str("init: fork failed: ");
        write_num(pid);
        write_str("\n");
    } else if (pid == 0) {
        write_str("init: child: after fork, exiting 42\n");
        for (;;)
            syscall3(QK_SYS_exit, 42, 0, 0);
    } else {
        int status = -1;
        write_str("init: fork -> child pid ");
        write_num(pid);
        write_str("\n");
        long w = syscall4(QK_SYS_wait4, pid, (long)&status, 0, 0);
        write_str("init: wait4 -> ");
        write_num(w);
        write_str(" status ");
        write_num(status);
        write_str("\n");
    }

    /* 2. fork() + execve(): the child replaces itself with /bin/hello. */
    pid = syscall3(QK_SYS_fork, 0, 0, 0);
    if (pid < 0) {
        write_str("init: fork failed: ");
        write_num(pid);
        write_str("\n");
    } else if (pid == 0) {
        char *hargv[3];
        hargv[0] = "hello";
        hargv[1] = "from execve";
        hargv[2] = 0;
        long r = syscall3(QK_SYS_execve, (long)"/bin/hello", (long)hargv, 0);
        write_str("init: child: execve failed: ");
        write_num(r);
        write_str("\n");
        for (;;)
            syscall3(QK_SYS_exit, 127, 0, 0);
    } else {
        int status = -1;
        write_str("init: fork -> child pid ");
        write_num(pid);
        write_str("\n");
        long w = syscall4(QK_SYS_wait4, pid, (long)&status, 0, 0);
        write_str("init: wait4 -> ");
        write_num(w);
        write_str(" status ");
        write_num(status);
        write_str("\n");
    }

    /* 3. pipe() + fork() + dup2() + execve(): capture /bin/echo output. */
    int fds[2];
    long pr = syscall3(QK_SYS_pipe, (long)fds, 0, 0);
    if (pr != 0) {
        write_str("init: pipe failed: ");
        write_num(pr);
        write_str("\n");
    } else {
        pid = syscall3(QK_SYS_fork, 0, 0, 0);
        if (pid < 0) {
            write_str("init: fork failed: ");
            write_num(pid);
            write_str("\n");
            syscall3(QK_SYS_close, fds[0], 0, 0);
            syscall3(QK_SYS_close, fds[1], 0, 0);
        } else if (pid == 0) {
            syscall3(QK_SYS_dup2, fds[1], 1, 0);
            syscall3(QK_SYS_close, fds[0], 0, 0);
            syscall3(QK_SYS_close, fds[1], 0, 0);
            char *eargv[3];
            eargv[0] = "echo";
            eargv[1] = "hello via pipe";
            eargv[2] = 0;
            long er = syscall3(QK_SYS_execve, (long)"/bin/echo", (long)eargv, 0);
            write_str("init: child: execve failed: ");
            write_num(er);
            write_str("\n");
            for (;;)
                syscall3(QK_SYS_exit, 127, 0, 0);
        } else {
            int status = -1;
            syscall3(QK_SYS_close, fds[1], 0, 0);
            char buf[64];
            long n = syscall3(QK_SYS_read, fds[0], (long)buf, sizeof(buf) - 1);
            if (n > 0) {
                buf[n] = 0;
                write_str("init: pipe got: ");
                write_str(buf);
            } else {
                write_str("init: pipe read failed: ");
                write_num(n);
                write_str("\n");
            }
            syscall3(QK_SYS_close, fds[0], 0, 0);
            long w = syscall4(QK_SYS_wait4, pid, (long)&status, 0, 0);
            write_str("init: wait4 -> ");
            write_num(w);
            write_str(" status ");
            write_num(status);
            write_str("\n");
        }
    }

    struct qk_timespec ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 20 * 1000 * 1000; /* 20 ms */
    long r = syscall3(QK_SYS_nanosleep, (long)&ts, 0, 0);
    if (r == 0)
        write_str("init: nanosleep done\n");
    else
        write_str("init: nanosleep failed\n");

    syscall3(QK_SYS_sched_yield, 0, 0, 0);

    write_str("init: exiting with status 0\n");
    for (;;)
        syscall3(QK_SYS_exit, 0, 0, 0);
}

__attribute__((naked, noreturn)) void _start(void)
{
    __asm__ volatile("mov %rsp, %rdi\n\tcall qk_start");
}
