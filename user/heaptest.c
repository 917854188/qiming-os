/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * heaptest: ring-3 check of brk(), anonymous mmap() and munmap().
 *
 *   - brk(0) returns a page-aligned break at the end of the loaded image
 *   - growing the heap yields zero-filled writable pages
 *   - shrinking frees pages; growing again gives fresh zero pages
 *   - brk below the initial break fails with -ENOMEM and leaves the break alone
 *   - anonymous mmap() returns page-aligned zeroed pages in the mmap window
 *   - a second mapping does not overlap; munmap() frees it and the gap is reused
 *   - bad mmap()/munmap() arguments fail with -EINVAL
 *   - touching a munmap()ed page faults (child dies with SIGSEGV)
 *   - fork() gives the child a private copy of the heap
 *
 * No libc: the program is linked with user/user.ld and embedded in the
 * initrd as /bin/heaptest.
 */
#include <qiming/syscall.h>

static inline long syscall1(long nr, long a)
{
    long ret;
    __asm__ volatile("syscall" : "=a"(ret) : "a"(nr), "D"(a) : "rcx", "r11", "memory");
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

static inline long syscall6(long nr, long a, long b, long c, long d, long e, long f)
{
    long ret;
    register long r10 __asm__("r10") = d;
    register long r8 __asm__("r8") = e;
    register long r9 __asm__("r9") = f;
    __asm__ volatile("syscall" : "=a"(ret)
                     : "a"(nr), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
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
    write_str("heaptest: ");
    write_str(ok ? "PASS " : "FAIL ");
    write_str(name);
    write_str("\n");
    if (ok)
        passed++;
    else
        failed++;
}

static long mmap_anon(long len)
{
    return syscall6(QK_SYS_mmap, 0, len, QK_PROT_READ | QK_PROT_WRITE,
                    QK_MAP_PRIVATE | QK_MAP_ANONYMOUS, -1, 0);
}

static long all_zero(const volatile signed char *p, long n)
{
    for (long i = 0; i < n; i++)
        if (p[i] != 0)
            return 0;
    return 1;
}

void qk_heaptest_start(long *sp)
{
    (void)sp;
    const long HEAP = 0x10000; /* 64 KiB */

    /* 1. brk(0) is the page-aligned end of the image. */
    long base = syscall1(QK_SYS_brk, 0);
    check(base >= 0x400000 && base < 0x7FC000 && (base & 0xFFF) == 0,
          "brk(0) -> page-aligned break above the image");

    /* 2. Growing maps zero-filled pages and the break is returned. */
    long target = base + HEAP;
    long r1 = syscall1(QK_SYS_brk, target);
    volatile signed char *heap = (volatile signed char *)base;
    long zero = 1;
    for (long off = 0; off < HEAP; off += 4096)
        if (!all_zero(heap + off, 32))
            zero = 0;
    check(r1 == target && zero, "brk grow -> zero-filled heap pages");

    /* 3. Written bytes survive in the heap. */
    for (long i = 0; i < HEAP; i++)
        heap[i] = (signed char)(i * 7 + 13);
    long readback = 1;
    for (long i = 0; i < HEAP; i++)
        if (heap[i] != (signed char)(i * 7 + 13))
            readback = 0;
    check(readback, "heap pages are writable and read back");

    /* 4. Shrinking frees pages; growing again yields fresh zero pages. */
    long r2 = syscall1(QK_SYS_brk, base + 0x4000);
    long r3 = syscall1(QK_SYS_brk, target);
    check(r2 == base + 0x4000 && r3 == target && all_zero(heap + 0x8000, 64) &&
          heap[4096] == (signed char)(4096 * 7 + 13),
          "brk shrink then regrow -> regrown page zeroed");

    /* 5. brk below the first break is refused and the break stays put. */
    long bad = syscall1(QK_SYS_brk, base - 4096);
    long cur = syscall1(QK_SYS_brk, 0);
    check(bad == -QK_ENOMEM && cur == target,
          "brk below start -> -ENOMEM, break unchanged");

    /* 6. Anonymous mmap returns zeroed writable pages in the mmap window. */
    long ma = mmap_anon(0x3000);
    long ma_ok = ma >= 0x10000000 && ma < 0x20000000 && (ma & 0xFFF) == 0;
    volatile signed char *mp = (volatile signed char *)ma;
    long mzero = ma_ok ? all_zero(mp, 0x3000) : 0;
    if (ma_ok) {
        for (long i = 0; i < 0x3000; i++)
            mp[i] = (signed char)(0x5A ^ (i & 0xFF));
    }
    long mread = ma_ok ? 1 : 0;
    if (ma_ok) {
        for (long i = 0; i < 0x3000; i++)
            if (mp[i] != (signed char)(0x5A ^ (i & 0xFF)))
                mread = 0;
    }
    check(ma_ok && mzero && mread,
          "mmap anonymous -> zeroed pages, writable, read back");

    /* 7. A second mapping is placed after the first one. */
    long mb = mmap_anon(0x2000);
    check(mb == ma + 0x3000 && all_zero((const volatile signed char *)mb, 0x2000),
          "second mmap does not overlap the first");

    /* 8. munmap frees the region and the next mmap reuses the gap. */
    long mu = syscall3(QK_SYS_munmap, ma, 0x3000, 0);
    long mc = mmap_anon(0x1000);
    check(mu == 0 && mc == ma, "munmap then mmap reuses the first gap");

    /* 9. Invalid mmap/munmap arguments are rejected with -EINVAL. */
    long e1 = syscall6(QK_SYS_mmap, 0, 0, QK_PROT_READ | QK_PROT_WRITE,
                       QK_MAP_PRIVATE | QK_MAP_ANONYMOUS, -1, 0);
    long e2 = syscall6(QK_SYS_mmap, 0, 0x1000, QK_PROT_READ | QK_PROT_WRITE,
                       QK_MAP_SHARED | QK_MAP_ANONYMOUS, -1, 0);
    long e3 = syscall6(QK_SYS_mmap, 0, 0x1000, QK_PROT_READ | QK_PROT_WRITE,
                       QK_MAP_PRIVATE | QK_MAP_ANONYMOUS, 0, 0);
    long e4 = syscall3(QK_SYS_munmap, 0x123, 0x1000, 0);
    check(e1 == -QK_EINVAL && e2 == -QK_EINVAL && e3 == -QK_EINVAL && e4 == -QK_EINVAL,
          "bad mmap/munmap arguments -> -EINVAL");

    /* 10. A munmap()ed page really is unmapped: a child that reads it faults. */
    syscall3(QK_SYS_munmap, mb, 0x2000, 0);
    long pid = syscall3(QK_SYS_fork, 0, 0, 0);
    if (pid == 0) {
        volatile signed char x = *(volatile signed char *)mb;
        (void)x;
        write_str("heaptest: FAIL child read unmapped memory\n");
        syscall3(QK_SYS_exit, 0, 0, 0);
    }
    int status = -1;
    long w = syscall4(QK_SYS_wait4, pid, (long)&status, 0, 0);
    check(w == pid && status == QK_SIGSEGV,
          "child reading a munmap()ed page dies with SIGSEGV");

    /* 11. fork() copies the heap: the child's write does not reach the parent. */
    signed char before = heap[0];
    pid = syscall3(QK_SYS_fork, 0, 0, 0);
    if (pid == 0) {
        heap[0] = 'Z';
        syscall3(QK_SYS_exit, 0, 0, 0);
    }
    status = -1;
    w = syscall4(QK_SYS_wait4, pid, (long)&status, 0, 0);
    check(w == pid && status == 0 && heap[0] == before,
          "fork copies the heap (child write is private)");

    write_str("heaptest: ");
    write_num(passed);
    write_str(" passed, ");
    write_num(failed);
    write_str(" failed\n");
    syscall3(QK_SYS_exit, failed ? 1 : 0, 0, 0);
}

__attribute__((naked, noreturn)) void _start(void)
{
    __asm__ volatile("mov %rsp, %rdi\n\t"
                     "call qk_heaptest_start\n\t"
                     "ud2");
}
