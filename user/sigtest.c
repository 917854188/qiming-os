/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * sigtest: ring-3 check of signal delivery and the small v1 syscalls.
 *
 *   - kill(child, SIGTERM) on a spinning child: wait4 reports status 15
 *   - a child that kills itself with SIGUSR1: wait4 reports status 10
 *   - a normally exiting child: waitpid reports status 7 << 8
 *   - kill on a missing pid fails with -ESRCH; signal 0 probes a pid
 *   - fchdir on an open directory descriptor changes the cwd
 *   - gettimeofday returns a sane wall-clock sample from the PIT
 *
 * No libc: the program is linked with user/user.ld and embedded in the
 * initrd as /bin/sigtest.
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
    write_str("sigtest: ");
    write_str(ok ? "PASS " : "FAIL ");
    write_str(name);
    write_str("\n");
    if (ok)
        passed++;
    else
        failed++;
}

static void spin_forever(void)
{
    for (;;)
        syscall3(QK_SYS_sched_yield, 0, 0, 0);
}

void qk_sigtest_start(long *sp)
{
    (void)sp;

    /* 1. SIGTERM kills a spinning child (it takes the signal on its next
     *    timer tick or syscall return). */
    long pid = syscall3(QK_SYS_fork, 0, 0, 0);
    if (pid == 0)
        spin_forever();
    struct qk_timespec ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 20 * 1000 * 1000;
    syscall3(QK_SYS_nanosleep, (long)&ts, 0, 0);
    long kr = syscall3(QK_SYS_kill, pid, QK_SIGTERM, 0);
    int status = -1;
    long w = syscall4(QK_SYS_wait4, pid, (long)&status, 0, 0);
    check(kr == 0 && w == pid && status == QK_SIGTERM,
          "kill(child, SIGTERM) -> wait status 15");

    /* 2. A child that kills itself with SIGUSR1. */
    pid = syscall3(QK_SYS_fork, 0, 0, 0);
    if (pid == 0) {
        syscall3(QK_SYS_kill, syscall1(QK_SYS_getpid, 0), QK_SIGUSR1, 0);
        write_str("sigtest: FAIL child survived SIGUSR1\n");
        spin_forever();
    }
    status = -1;
    w = syscall4(QK_SYS_wait4, pid, (long)&status, 0, 0);
    check(w == pid && status == QK_SIGUSR1,
          "self kill SIGUSR1 -> wait status 10");

    /* 3. A normally exiting child reaped with waitpid. */
    pid = syscall3(QK_SYS_fork, 0, 0, 0);
    if (pid == 0)
        syscall3(QK_SYS_exit, 7, 0, 0);
    status = -1;
    w = syscall3(QK_SYS_waitpid, pid, (long)&status, 0);
    check(w == pid && status == (7 << 8),
          "waitpid normal exit -> wait status 1792");

    /* 4. kill on a missing pid fails with -ESRCH; signal 0 probes a live pid. */
    long kr_missing = syscall3(QK_SYS_kill, 9999, QK_SIGTERM, 0);
    long kr_zero = syscall3(QK_SYS_kill, syscall1(QK_SYS_getpid, 0), 0, 0);
    check(kr_missing == -QK_ESRCH && kr_zero == 0,
          "kill missing pid -> -ESRCH, signal 0 -> 0");

    /* 5. fchdir on an open directory descriptor. */
    long fd = syscall3(QK_SYS_open, (long)"/etc", QK_O_RDONLY, 0);
    long fr = fd >= 0 ? syscall1(QK_SYS_fchdir, fd) : fd;
    char cwd[64];
    long cr = syscall3(QK_SYS_getcwd, (long)cwd, sizeof(cwd), 0);
    check(fd >= 0 && fr == 0 && cr > 0 && cwd[0] == '/' && cwd[1] == 'e'
          && cwd[2] == 't' && cwd[3] == 'c' && cwd[4] == '\0',
          "fchdir on /etc -> getcwd \"\/etc\"");
    if (fd >= 0)
        syscall1(QK_SYS_close, fd);
    syscall1(QK_SYS_chdir, (long)"/");

    /* 6. gettimeofday from the 100 Hz PIT. */
    struct qk_timeval tv;
    tv.tv_sec = -1;
    tv.tv_usec = -1;
    long tr = syscall3(QK_SYS_gettimeofday, (long)&tv, 0, 0);
    check(tr == 0 && tv.tv_sec >= 0 && tv.tv_usec >= 0
          && tv.tv_usec < 1000000,
          "gettimeofday -> sane tv_sec/tv_usec");

    write_str("sigtest: ");
    write_num(passed);
    write_str(" passed, ");
    write_num(failed);
    write_str(" failed\n");
    syscall3(QK_SYS_exit, failed ? 1 : 0, 0, 0);
}

__attribute__((naked, noreturn)) void _start(void)
{
    __asm__ volatile("mov %rsp, %rdi\n\t"
                     "call qk_sigtest_start\n\t"
                     "ud2");
}
