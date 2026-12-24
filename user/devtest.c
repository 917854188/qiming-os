/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * devtest: ring-3 check of the /dev character-device nodes and ioctl.
 *
 *   - /dev/null: writes are accepted and discarded, reads return EOF
 *   - /dev/zero: reads return zero bytes, writes are discarded
 *   - ioctl(TIOCGWINSZ) on the console and /dev/tty returns 80x25
 *   - ioctl on a non-terminal descriptor fails with -ENOTTY
 *   - stat("/dev/null") reports a character device (S_IFCHR)
 *   - access-mode checks on a device descriptor (read/write -> -EBADF)
 *   - /dev/mem reads fail with -EPERM; unlinking a device fails with -EPERM
 *   - lseek on a device fails with -ESPIPE
 *
 * No libc: the program is linked with user/user.ld and embedded in the
 * initrd as /bin/devtest.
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
    write_str("devtest: ");
    write_str(ok ? "PASS " : "FAIL ");
    write_str(name);
    write_str("\n");
    if (ok)
        passed++;
    else
        failed++;
}

static long open_dev(const char *path, long flags)
{
    return syscall3(QK_SYS_open, (long)path, flags, 0);
}

void qk_devtest_start(long *sp)
{
    (void)sp;

    /* 1. /dev/null: write succeeds, read returns EOF. */
    long fd = open_dev("/dev/null", QK_O_RDWR);
    long w = syscall3(QK_SYS_write, fd, (long)"abc", 3);
    char buf[8];
    long r = syscall3(QK_SYS_read, fd, (long)buf, sizeof(buf));
    check(fd >= 3 && w == 3 && r == 0,
          "/dev/null discards writes and reads EOF");
    if (fd >= 3)
        syscall1(QK_SYS_close, fd);

    /* 2. /dev/zero: reads return zero bytes. */
    fd = open_dev("/dev/zero", QK_O_RDONLY);
    for (int i = 0; i < 8; i++)
        buf[i] = 0x55;
    r = syscall3(QK_SYS_read, fd, (long)buf, 8);
    long zero = 1;
    for (int i = 0; i < 8; i++) {
        if (buf[i] != 0)
            zero = 0;
    }
    check(fd >= 3 && r == 8 && zero, "/dev/zero reads zero bytes");
    if (fd >= 3)
        syscall1(QK_SYS_close, fd);

    /* 3. /dev/zero accepts (and discards) writes. */
    fd = open_dev("/dev/zero", QK_O_WRONLY);
    w = syscall3(QK_SYS_write, fd, (long)"data", 4);
    check(fd >= 3 && w == 4, "/dev/zero discards writes");
    if (fd >= 3)
        syscall1(QK_SYS_close, fd);

    /* 4. ioctl(TIOCGWINSZ) on the console. */
    struct qk_winsize ws;
    ws.ws_row = 0;
    ws.ws_col = 0;
    long io = syscall3(QK_SYS_ioctl, 1, QK_TIOCGWINSZ, (long)&ws);
    check(io == 0 && ws.ws_row == 25 && ws.ws_col == 80,
          "ioctl(1, TIOCGWINSZ) -> 25x80");

    /* 5. ioctl on a non-terminal descriptor fails with -ENOTTY. */
    fd = open_dev("/dev/null", QK_O_RDONLY);
    io = syscall3(QK_SYS_ioctl, fd, QK_TIOCGWINSZ, (long)&ws);
    check(fd >= 3 && io == -QK_ENOTTY,
          "ioctl(/dev/null, TIOCGWINSZ) -> -ENOTTY");

    /* 6. stat("/dev/null") reports a character device. */
    if (fd >= 3)
        syscall1(QK_SYS_close, fd);
    struct qk_stat st;
    long sr = syscall2(QK_SYS_stat, (long)"/dev/null", (long)&st);
    check(sr == 0 && (st.st_mode & 0170000) == QK_S_IFCHR,
          "stat(/dev/null) -> S_IFCHR");

    /* 7. Access-mode checks on a device descriptor. */
    fd = open_dev("/dev/null", QK_O_RDONLY);
    w = syscall3(QK_SYS_write, fd, (long)"x", 1);
    long fd2 = open_dev("/dev/null", QK_O_WRONLY);
    r = syscall3(QK_SYS_read, fd2, (long)buf, 1);
    check(w == -QK_EBADF && r == -QK_EBADF,
          "read/write ignore the descriptor access mode");
    if (fd >= 3)
        syscall1(QK_SYS_close, fd);
    if (fd2 >= 3)
        syscall1(QK_SYS_close, fd2);

    /* 8. /dev/mem reads fail with -EPERM. */
    fd = open_dev("/dev/mem", QK_O_RDONLY);
    r = syscall3(QK_SYS_read, fd, (long)buf, 1);
    check(r == -QK_EPERM, "/dev/mem read -> -EPERM");
    if (fd >= 3)
        syscall1(QK_SYS_close, fd);

    /* 9. Device nodes cannot be unlinked. */
    long ur = syscall1(QK_SYS_unlink, (long)"/dev/null");
    check(ur == -QK_EPERM, "unlink(/dev/null) -> -EPERM");

    /* 10. /dev/tty is a terminal (ioctl works). */
    fd = open_dev("/dev/tty", QK_O_RDWR);
    ws.ws_row = 0;
    ws.ws_col = 0;
    io = syscall3(QK_SYS_ioctl, fd, QK_TIOCGWINSZ, (long)&ws);
    check(fd >= 3 && io == 0 && ws.ws_row == 25 && ws.ws_col == 80,
          "/dev/tty ioctl(TIOCGWINSZ) -> 25x80");

    /* 11. lseek on a device fails with -ESPIPE. */
    long lr = syscall3(QK_SYS_lseek, fd, 0, QK_SEEK_SET);
    check(lr == -QK_ESPIPE, "lseek(/dev/tty) -> -ESPIPE");
    if (fd >= 3)
        syscall1(QK_SYS_close, fd);

    write_str("devtest: ");
    write_num(passed);
    write_str(" passed, ");
    write_num(failed);
    write_str(" failed\n");
    syscall1(QK_SYS_exit, failed ? 1 : 0);
    for (;;)
        ;
}

__attribute__((naked, noreturn)) void _start(void)
{
    __asm__ volatile("mov %rsp, %rdi\n\tcall qk_devtest_start");
    for (;;)
        ;
}
