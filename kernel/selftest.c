/* SPDX-License-Identifier: GPL-2.0-only */
#include "selftest.h"
#include "types.h"
#include "printf.h"
#include "string.h"
#include "pmm.h"
#include "kheap.h"
#include "paging.h"
#include "pit.h"
#include "layout.h"

/*
 * Kernel self-tests, run from the shell with `selftest`.
 * They exercise the core subsystems without rebooting; each test cleans up
 * after itself so repeated runs give the same result.
 */

static int st_passed;
static int st_failed;

static void check(bool ok, const char *name, const char *detail)
{
    if (ok) {
        st_passed++;
        kprintf("[PASS] %s\n", name);
    } else {
        st_failed++;
        if (detail && detail[0])
            kprintf("[FAIL] %s: %s\n", name, detail);
        else
            kprintf("[FAIL] %s\n", name);
    }
}

static void test_snprintf(void)
{
    char buf[64];
    int n = ksnprintf(buf, sizeof(buf), "%d %x %X %s %u %c %p", -42, 0xBEEF, 0xBEEF,
                      "ok", 7u, 'Z', (void *)0x1234);
    bool ok = (n == (int)strlen(buf)) &&
              (strcmp(buf, "-42 beef BEEF ok 7 Z 0x0000000000001234") == 0);
    check(ok, "ksnprintf formatting", buf);

    int t = ksnprintf(buf, 4, "%s", "abcdef");
    check(t == 6 && buf[3] == '\0' && strcmp(buf, "abc") == 0,
          "ksnprintf truncation", buf);

    ksnprintf(buf, sizeof(buf), "%lld %llu", -1234567890123LL, 1234567890123ULL);
    check(strcmp(buf, "-1234567890123 1234567890123") == 0,
          "ksnprintf 64-bit integers", buf);
}

static void test_pmm(void)
{
    u64 before = pmm_free_frames_count();

    u64 a = pmm_alloc_frame();
    u64 b = pmm_alloc_frame();
    bool ok = a != 0 && b != 0 && a != b && (a & 0xFFF) == 0 && (b & 0xFFF) == 0 &&
              pmm_free_frames_count() == before - 2;

    if (ok) {
        /* Fresh frames must arrive zeroed. */
        u64 *pa = (u64 *)phys_to_virt(a);
        ok = pa[0] == 0 && pa[PAGE_SIZE / 8 - 1] == 0;
    }

    u64 c = pmm_alloc_frames(8);
    ok = ok && c != 0 && (c & 0xFFF) == 0 && pmm_free_frames_count() == before - 10;

    pmm_free_frame(a);
    pmm_free_frame(b);
    pmm_free_frames(c, 8);
    ok = ok && pmm_free_frames_count() == before;

    check(ok, "pmm alloc/free accounting", NULL);
}

static void test_kheap(void)
{
    bool ok = true;

    void *p = kmalloc(100);
    void *q = kzalloc(4096);
    ok = ok && p != NULL && q != NULL;
    if (p && q) {
        memset(p, 0xAB, 100);
        ok = ok && ((u8 *)p)[0] == 0xAB && ((u8 *)p)[99] == 0xAB;
        ok = ok && ((u8 *)q)[0] == 0 && ((u8 *)q)[4095] == 0;
        ok = ok && (uintptr_t)p % 16 == 0 && (uintptr_t)q % 16 == 0;
    }
    kfree(p);
    kfree(q);

    /* A large allocation after freeing must still succeed. */
    void *r = kmalloc(8192);
    ok = ok && r != NULL;
    kfree(r);

    check(ok, "kheap alloc/free/zero", NULL);
}

static void test_paging(void)
{
    const u64 va = 0x4000000000ULL; /* 256 GiB, inside the PML4[0] window */
    u64 *pml4 = paging_kernel_pml4();
    u64 before = pmm_free_frames_count();
    bool ok = true;

    u64 pa = pmm_alloc_frame();
    if (!pa) {
        check(false, "paging map/translate/unmap", "out of physical memory");
        return;
    }

    u64 *backing = (u64 *)phys_to_virt(pa);
    *backing = 0;

    ok = paging_map(pml4, va, pa, PTE_RW);
    if (!ok) {
        pmm_free_frame(pa);
        check(false, "paging map/translate/unmap", "paging_map failed");
        return;
    }

    ok = ok && paging_translate(pml4, va) == pa;
    ok = ok && paging_translate(pml4, va + 0x123) == pa + 0x123;

    volatile u64 *mapped = (volatile u64 *)va;
    *mapped = 0xCAFEBABE12345678ULL;
    ok = ok && *backing == 0xCAFEBABE12345678ULL;
    *backing = 0x0F0F0F0F0F0F0F0FULL;
    ok = ok && *mapped == 0x0F0F0F0F0F0F0F0FULL;

    paging_unmap(pml4, va);
    ok = ok && paging_translate(pml4, va) == 0;
    pmm_free_frame(pa);

    u64 after = pmm_free_frames_count();
    bool leak = after != before;
    check(ok && !leak, "paging map/translate/unmap", leak ? "page-table frames leaked" : NULL);
}

static void test_timer(void)
{
    u64 t0 = pit_ticks();
    u64 spins = 0;
    while (pit_ticks() == t0 && spins < 200000000ULL)
        spins++;
    check(pit_ticks() > t0, "pit timer ticking", "timer interrupt did not fire");
}

void selftest_run(void)
{
    st_passed = 0;
    st_failed = 0;

    kprintf("running kernel self-tests...\n");
    test_snprintf();
    test_pmm();
    test_kheap();
    test_paging();
    test_timer();
    kprintf("selftest: %d passed, %d failed\n", st_passed, st_failed);
}
