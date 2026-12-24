/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * User-mode fault demo.
 *
 * Prints a line and then deliberately writes to address 0.  The kernel must
 * kill only this process (SIGSEGV, exit status 139) and keep running; the
 * test suite runs this program and then keeps using the shell.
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

void _start(void)
{
    write_str("fault: about to write to NULL\n");
    volatile unsigned long *p = (volatile unsigned long *)0;
    *p = 0xDEADBEEF;
    /* Not reached: the #PF handler terminates the process. */
    write_str("fault: BUG - write to NULL did not fault\n");
    syscall3(QK_SYS_exit, 1, 0, 0);
    for (;;)
        ;
}
