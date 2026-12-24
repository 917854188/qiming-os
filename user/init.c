/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Minimal ring-3 init program for QimingOS.
 *
 * It is compiled as a static ELF64, embedded into the kernel image and loaded
 * by the kernel's ELF loader.  It only uses the UAPI and raw `syscall`
 * instructions (no libc), which makes it a good end-to-end test of user
 * mode: address-space switching, ring transitions and the syscall entry.
 */
#include <qiming/syscall.h>

#define SYS_write       QK_SYS_write
#define SYS_exit        QK_SYS_exit
#define SYS_getpid      QK_SYS_getpid
#define SYS_nanosleep   QK_SYS_nanosleep
#define SYS_sched_yield QK_SYS_sched_yield

static inline long syscall3(long nr, long a, long b, long c)
{
    long ret;
    __asm__ volatile("syscall"
                     : "=a"(ret)
                     : "a"(nr), "D"(a), "S"(b), "d"(c)
                     : "rcx", "r11", "memory");
    return ret;
}

static long write_str(const char *s)
{
    long n = 0;
    while (s[n])
        n++;
    return syscall3(SYS_write, 1, (long)s, n);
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
    syscall3(SYS_write, 1, (long)out, j);
}

void _start(void)
{
    write_str("init: hello from ring 3\n");

    long pid = syscall3(SYS_getpid, 0, 0, 0);
    write_str("init: getpid -> ");
    write_u64((unsigned long)pid);
    write_str("\n");

    struct qk_timespec ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 20 * 1000 * 1000; /* 20 ms */
    long r = syscall3(SYS_nanosleep, (long)&ts, 0, 0);
    if (r == 0)
        write_str("init: nanosleep done\n");
    else
        write_str("init: nanosleep failed\n");

    syscall3(SYS_sched_yield, 0, 0, 0);

    write_str("init: exiting with status 0\n");
    for (;;)
        syscall3(SYS_exit, 0, 0, 0);
}
