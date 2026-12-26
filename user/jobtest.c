/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * jobtest: ring-3 check of stopping signals and wait4() job-control options.
 *
 *   - SIGSTOP stops a child; wait4(WUNTRACED) reports WIFSTOPPED/WSTOPSIG;
 *     SIGCONT resumes it and wait4() then reaps its exit status
 *   - SIGTSTP stops the child by default; after SIGCONT, wait4(WCONTINUED)
 *     reports status 0xffff before the child exits
 *   - SIGKILL wakes a stopped child and kills it (WIFSIGNALED/WTERMSIG)
 *   - wait4(WNOHANG) returns 0 while the child is still running and the
 *     exit status once it finishes
 *   - a child that ignores SIGTSTP is not stopped by it
 *
 * No libc: the program is linked with user/user.ld and embedded in the
 * initrd as /bin/jobtest.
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
    write_str("jobtest: ");
    write_str(ok ? "PASS " : "FAIL ");
    write_str(name);
    write_str("\n");
    if (ok)
        passed++;
    else
        failed++;
}

static void sleep_ms(long ms)
{
    struct qk_timespec ts;

    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    syscall2(QK_SYS_nanosleep, (long)&ts, 0);
}

static long fork_child(void)
{
    return syscall3(QK_SYS_fork, 0, 0, 0);
}

static void stop_self(int sig)
{
    syscall2(QK_SYS_kill, syscall1(QK_SYS_getpid, 0), sig);
}

static void child_exit(int code)
{
    syscall1(QK_SYS_exit, code);
    for (;;)
        ;
}

void qk_jobtest_start(long *sp)
{
    (void)sp;
    int st;
    long w;

    /* 1. SIGSTOP is reported with WUNTRACED and SIGCONT resumes the child. */
    long pid = fork_child();
    if (pid == 0) {
        stop_self(QK_SIGSTOP);
        child_exit(0);
    }
    st = 0;
    w = syscall4(QK_SYS_wait4, pid, (long)&st, QK_WUNTRACED, 0);
    long ok_stop = (w == pid && QK_WIFSTOPPED(st) &&
                    QK_WSTOPSIG(st) == QK_SIGSTOP);
    syscall2(QK_SYS_kill, pid, QK_SIGCONT);
    st = 0;
    w = syscall4(QK_SYS_wait4, pid, (long)&st, 0, 0);
    check(ok_stop && w == pid && QK_WIFEXITED(st) && QK_WEXITSTATUS(st) == 0,
          "SIGSTOP/WUNTRACED reports the stop and SIGCONT resumes the child");

    /* 2. SIGTSTP stop, SIGCONT continuation report, then normal exit. */
    pid = fork_child();
    if (pid == 0) {
        stop_self(QK_SIGTSTP);
        sleep_ms(30);
        child_exit(0);
    }
    st = 0;
    w = syscall4(QK_SYS_wait4, pid, (long)&st, QK_WUNTRACED, 0);
    long ok_tstp = (w == pid && QK_WIFSTOPPED(st) &&
                    QK_WSTOPSIG(st) == QK_SIGTSTP);
    syscall2(QK_SYS_kill, pid, QK_SIGCONT);
    st = 0;
    long wc = syscall4(QK_SYS_wait4, pid, (long)&st, QK_WCONTINUED, 0);
    long ok_cont = (wc == pid && st == 0xffff);
    st = 0;
    w = syscall4(QK_SYS_wait4, pid, (long)&st, 0, 0);
    check(ok_tstp && ok_cont && w == pid && QK_WIFEXITED(st) &&
          QK_WEXITSTATUS(st) == 0,
          "SIGTSTP stops and SIGCONT reports 0xffff with WCONTINUED");

    /* 3. SIGKILL wakes a stopped child and kills it. */
    pid = fork_child();
    if (pid == 0) {
        stop_self(QK_SIGSTOP);
        child_exit(0);
    }
    st = 0;
    w = syscall4(QK_SYS_wait4, pid, (long)&st, QK_WUNTRACED, 0);
    long ok_kstop = (w == pid && QK_WIFSTOPPED(st));
    syscall2(QK_SYS_kill, pid, QK_SIGKILL);
    st = 0;
    w = syscall4(QK_SYS_wait4, pid, (long)&st, 0, 0);
    check(ok_kstop && w == pid && QK_WIFSIGNALED(st) &&
          QK_WTERMSIG(st) == QK_SIGKILL,
          "SIGKILL wakes and kills a stopped child");

    /* 4. WNOHANG reports 0 while the child runs and the status afterwards. */
    pid = fork_child();
    if (pid == 0) {
        sleep_ms(40);
        child_exit(7);
    }
    st = 0;
    long wn = syscall4(QK_SYS_wait4, pid, (long)&st, QK_WNOHANG, 0);
    long ok_nohang = (wn == 0);
    sleep_ms(120);
    st = 0;
    w = syscall4(QK_SYS_wait4, pid, (long)&st, 0, 0);
    check(ok_nohang && w == pid && QK_WIFEXITED(st) && QK_WEXITSTATUS(st) == 7,
          "WNOHANG returns 0 then the exit status 7");

    /* 5. A child that ignores SIGTSTP keeps running. */
    pid = fork_child();
    if (pid == 0) {
        struct qk_sigaction sa;
        sa.sa_handler = QK_SIG_IGN;
        sa.sa_flags = 0;
        sa.sa_restorer = 0;
        syscall3(QK_SYS_sigaction, QK_SIGTSTP, (long)&sa, 0);
        sleep_ms(40);
        child_exit(33);
    }
    sleep_ms(15);
    syscall2(QK_SYS_kill, pid, QK_SIGTSTP);
    st = 0;
    w = syscall4(QK_SYS_wait4, pid, (long)&st, QK_WUNTRACED, 0);
    check(w == pid && QK_WIFEXITED(st) && QK_WEXITSTATUS(st) == 33,
          "a child ignoring SIGTSTP is not stopped");

    write_str("jobtest: ");
    write_num(passed);
    write_str(" passed, ");
    write_num(failed);
    write_str(" failed\n");
    child_exit(failed ? 1 : 0);
}

__attribute__((naked)) void _start(void)
{
    __asm__ volatile("mov %rsp, %rdi\n"
                     "call qk_jobtest_start\n"
                     "ud2\n");
}
