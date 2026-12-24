/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * /bin/hello: a tiny program stored in the ramfs, loaded by execve().
 * It prints its argc and argv[1] and exits with status 0.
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
        u = (unsigned long)(-v);
    } else {
        u = (unsigned long)v;
    }
    if (u == 0)
        buf[i++] = '0';
    while (u > 0) {
        buf[i++] = (char)('0' + (u % 10));
        u /= 10;
    }
    char out[24];
    int j = 0;
    while (i > 0)
        out[j++] = buf[--i];
    syscall3(QK_SYS_write, 1, (long)out, j);
}

void qk_hello_start(long *sp)
{
    long argc = sp[0];
    char **argv = (char **)(sp + 1);

    write_str("hello: from execve, argc=");
    write_num(argc);
    if (argc > 1) {
        write_str(" argv[1]=");
        write_str(argv[1]);
    }
    write_str("\n");

    for (;;)
        syscall3(QK_SYS_exit, 0, 0, 0);
}

__attribute__((naked, noreturn)) void _start(void)
{
    __asm__ volatile("mov %rsp, %rdi\n\tcall qk_hello_start");
}
