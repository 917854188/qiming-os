/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sighandler: ring-3 check of sigaction()/sigreturn() and Ctrl-C.
 *
 *   sighandler      installs handlers and verifies:
 *       1. a handler runs on SIGUSR1, returns through sigreturn() and the
 *          interrupted loop resumes with the state it had before
 *       2. SIG_IGN makes a signal a no-op (the child exits normally)
 *       3. the default action still terminates a child that has a handler
 *          for a different signal
 *       4. sigaction() can query the previous action and restore SIG_DFL
 *   sighandler -c   waits for Ctrl-C on the console: the SIGINT handler
 *                   runs and read() returns -QK_EINTR
 *
 * No libc: the program is linked with user/user.ld and embedded in the
 * initrd as /bin/sighandler.
 */
#include <qiming/syscall.h>

static inline long syscall1(long nr, long a)
{
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(nr), "D"(a) : "rcx", "r11", "memory");
    return ret;
}

static inline long syscall2(long nr, long a, long b)
{
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(nr), "D"(a), "S"(b)
                     : "rcx", "r11", "memory");
    return ret;
}

static inline long syscall3(long nr, long a, long b, long c)
{
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(nr), "D"(a), "S"(b), "d"(c)
                     : "rcx", "r11", "memory");
    return ret;
}

static inline long syscall4(long nr, long a, long b, long c, long d)
{
    long ret;
    register long r10 __asm__("r10") = d;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(nr), "D"(a), "S"(b), "d"(c), "r"(r10)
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

static void write_num(long v)
{
    char buf[24];
    int i = 0;
    unsigned long u;
    if (v < 0) {
        write_str("-");
        u = (unsigned long)(-(v + 1)) + 1;
    } else {
        u = (unsigned long)v;
    }
    if (u == 0) {
        buf[i++] = '0';
    } else {
        while (u > 0) {
            buf[i++] = (char)('0' + (u % 10));
            u /= 10;
        }
    }
    while (i > 0)
        syscall3(QK_SYS_write, 1, (long)&buf[--i], 1);
}

static long passed;
static long failed;

static void check(long ok, const char *name)
{
    write_str("sighandler: ");
    write_str(ok ? "PASS " : "FAIL ");
    write_str(name);
    write_str("\n");
    if (ok)
        passed++;
    else
        failed++;
}

static void finish(void)
{
    write_str("sighandler: ");
    write_num(passed);
    write_str(" passed, ");
    write_num(failed);
    write_str(" failed\n");
    syscall3(QK_SYS_exit, failed ? 1 : 0, 0, 0);
}

static volatile long got_signal;

static void on_signal(int sig)
{
    got_signal = sig;
}

static long install_signal(int sig, unsigned long handler)
{
    struct qk_sigaction sa;
    sa.sa_handler = handler;
    sa.sa_flags = 0;
    sa.sa_restorer = 0;
    return syscall3(QK_SYS_sigaction, sig, (long)&sa, 0);
}

static void sleep_ms(long ms)
{
    struct qk_timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000 * 1000;
    syscall2(QK_SYS_nanosleep, (long)&ts, 0);
}

static void spin_forever(void)
{
    for (;;)
        syscall3(QK_SYS_sched_yield, 0, 0, 0);
}

static void test_handlers(void)
{
    /* 1. A handler for SIGUSR1 runs, returns through sigreturn(), and the
     *    child's loop resumes and sees the flag, then exits 42. */
    long r = install_signal(QK_SIGUSR1, (unsigned long)on_signal);
    got_signal = 0;
    long pid = syscall1(QK_SYS_fork, 0);
    if (pid == 0) {
        while (got_signal == 0)
            syscall1(QK_SYS_sched_yield, 0);
        syscall1(QK_SYS_exit, got_signal == QK_SIGUSR1 ? 42 : 43);
    }
    sleep_ms(20);
    syscall2(QK_SYS_kill, pid, QK_SIGUSR1);
    int status = -1;
    long w = syscall4(QK_SYS_wait4, pid, (long)&status, 0, 0);
    check(r == 0 && pid > 0 && w == pid && status == (42 << 8),
          "SIGUSR1 handler runs, sigreturn resumes the loop (exit 42)");

    /* 2. SIG_IGN: the child survives SIGUSR2 and exits normally. */
    pid = syscall1(QK_SYS_fork, 0);
    if (pid == 0) {
        install_signal(QK_SIGUSR2, QK_SIG_IGN);
        sleep_ms(60);
        syscall1(QK_SYS_exit, 5);
    }
    sleep_ms(20);
    syscall2(QK_SYS_kill, pid, QK_SIGUSR2);
    status = -1;
    w = syscall4(QK_SYS_wait4, pid, (long)&status, 0, 0);
    check(w == pid && status == (5 << 8),
          "SIG_IGN makes SIGUSR2 harmless (exit 5)");

    /* 3. A child with a SIGUSR1 handler but no SIGTERM handler still dies
     *    on SIGTERM with the default action. */
    pid = syscall1(QK_SYS_fork, 0);
    if (pid == 0) {
        install_signal(QK_SIGUSR1, (unsigned long)on_signal);
        spin_forever();
    }
    sleep_ms(20);
    syscall2(QK_SYS_kill, pid, QK_SIGTERM);
    status = -1;
    w = syscall4(QK_SYS_wait4, pid, (long)&status, 0, 0);
    check(w == pid && status == QK_SIGTERM,
          "default action still terminates on an unhandled signal");

    /* 4. sigaction() reports the previous action and restores SIG_DFL. */
    struct qk_sigaction old;
    old.sa_handler = 0x1234;
    long q1 = syscall3(QK_SYS_sigaction, QK_SIGUSR1, 0, (long)&old);
    long dfl = install_signal(QK_SIGUSR1, QK_SIG_DFL);
    struct qk_sigaction old2;
    old2.sa_handler = 0x5678;
    long q2 = syscall3(QK_SYS_sigaction, QK_SIGUSR1, 0, (long)&old2);
    check(q1 == 0 && old.sa_handler == (unsigned long)on_signal && dfl == 0 &&
          q2 == 0 && old2.sa_handler == QK_SIG_DFL,
          "sigaction queries the old action and restores SIG_DFL");
}

static void ctrlc_mode(void)
{
    got_signal = 0;
    long r = install_signal(QK_SIGINT, (unsigned long)on_signal);
    if (r != 0) {
        check(0, "SIGINT handler install failed");
        finish();
    }
    write_str("sighandler: waiting for ctrl-c\n");
    char buf[32];
    long n = syscall3(QK_SYS_read, 0, (long)buf, sizeof(buf));
    check(n == -QK_EINTR && got_signal == QK_SIGINT,
          "Ctrl-C runs the SIGINT handler and read returns -EINTR");
    finish();
}

void qk_sighandler_start(long *sp)
{
    long argc = sp[0];
    char **argv = (char **)&sp[1];
    if (argc >= 2 && argv[1][0] == '-' && argv[1][1] == 'c' && argv[1][2] == '\0') {
        ctrlc_mode();
        return;
    }
    test_handlers();
    finish();
}

__attribute__((naked, noreturn)) void _start(void)
{
    __asm__ volatile("mov %rsp, %rdi\n\t"
                     "call qk_sighandler_start\n\t"
                     "ud2");
}
