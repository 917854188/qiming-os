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
#include "sched.h"
#include "spinlock.h"
#include "vfs.h"
#include "blk.h"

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
    u64 base_blocks = kheap_block_count();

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

    ok = ok && kheap_block_count() == base_blocks && kheap_validate();
    check(ok, "kheap alloc/free/zero/coalesce", NULL);

    /* Failure paths and hardening.  The heap already holds the boot-time VFS
     * nodes and file buffers, so "near-full" means the largest free block. */
    void *too_big = kmalloc(kheap_size() + 16);
    u64 big = kheap_largest_free();
    void *almost = big ? kmalloc((size_t)big) : NULL;
    bool fok = (too_big == NULL) && (almost != NULL);
    if (almost)
        ((u8 *)almost)[0] = 0x5A;
    void *over = kmalloc((size_t)big + 16);
    kfree(almost);
    fok = fok && over == NULL;
    fok = fok && kheap_validate() && kheap_block_count() == base_blocks;
    check(fok, "kheap failure paths: oversized returns NULL, largest free block fits", NULL);
}

static void test_kheap_stress(void)
{
    enum { N = 64 };
    void *ptrs[N];
    u64 base_blocks = kheap_block_count();
    bool ok = true;

    for (int i = 0; i < N; i++) {
        size_t sz = (size_t)((i * 97) % 1024) + 8;
        ptrs[i] = kmalloc(sz);
        if (!ptrs[i]) {
            ok = false;
            break;
        }
        memset(ptrs[i], (u8)(i + 1), sz);
    }

    for (int i = 0; i < N; i++) {
        if (!ptrs[i])
            continue;
        size_t sz = (size_t)((i * 97) % 1024) + 8;
        u8 *bytes = (u8 *)ptrs[i];
        for (size_t j = 0; j < sz; j++) {
            if (bytes[j] != (u8)(i + 1)) {
                ok = false;
                break;
            }
        }
    }

    for (int i = 0; i < N; i += 2)
        kfree(ptrs[i]);
    ok = ok && kheap_validate();

    for (int i = 1; i < N; i += 2)
        kfree(ptrs[i]);
    ok = ok && kheap_validate() && kheap_block_count() == base_blocks;

    check(ok, "kheap stress: 64 blocks with content guards and full coalescing", NULL);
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

    /* Mapping over an existing page must be refused. */
    ok = ok && !paging_map(pml4, va, pa, PTE_RW);

    paging_unmap(pml4, va);
    ok = ok && paging_translate(pml4, va) == 0;

    /* Unmapped pages can be mapped again without leaking page tables. */
    ok = ok && paging_map(pml4, va, pa, PTE_RW) &&
         paging_translate(pml4, va) == pa;
    paging_unmap(pml4, va);
    ok = ok && paging_translate(pml4, va) == 0;

    pmm_free_frame(pa);

    u64 after = pmm_free_frames_count();
    bool leak = after != before;
    check(ok && !leak, "paging map/translate/unmap/remap", leak ? "page-table frames leaked" : NULL);
}

static void test_paging_high(void)
{
    if (pmm_top_phys() <= PHYSMAP_SIZE) {
        kprintf("[SKIP] paging: high physmap above 1 GiB (no RAM above 1 GiB)\n");
        return;
    }

    u64 h = pmm_alloc_frame_above(PHYSMAP_SIZE);
    bool ok = h >= PHYSMAP_SIZE && h < MAX_PHYS_MEM;
    if (ok) {
        u8 *v = (u8 *)phys_to_virt(h);
        for (int i = 0; i < 64; i++)
            v[i * 64] = (u8)(0xA5 ^ i);
        for (int i = 0; i < 64; i++)
            ok = ok && v[i * 64] == (u8)(0xA5 ^ i);
        u64 *pml4 = paging_kernel_pml4();
        ok = ok && paging_translate(pml4, (u64)v) == h;
        ok = ok && paging_translate(pml4, (u64)v + 0x12345) == h + 0x12345;
        pmm_free_frame(h);
    }

    char detail[64];
    ksnprintf(detail, sizeof(detail), "frame at 0x%llx", h);
    check(ok, "paging: high physmap above 1 GiB usable", detail);
}

static volatile u64 sched_worker_done_tick;
static volatile int sched_worker_ran;

static void sched_worker(void)
{
    sched_worker_ran = 1;
    sched_sleep_ms(30);
    sched_worker_done_tick = pit_ticks();
}

static void test_sched(void)
{
    sched_worker_ran = 0;
    sched_worker_done_tick = 0;
    int id = sched_create("st_worker", sched_worker);
    u64 t0 = pit_ticks();
    sched_sleep_ms(80);
    u64 elapsed = pit_ticks() - t0;
    bool ok = id >= 0 && sched_worker_ran && sched_worker_done_tick != 0 &&
              elapsed >= 6 && elapsed <= 40;

    char detail[96];
    ksnprintf(detail, sizeof(detail), "created=%d ran=%d elapsed=%llu ticks",
              id, sched_worker_ran, elapsed);
    check(ok, "scheduler: sleep/wake with timer preemption", detail);
}

static void test_spinlock(void)
{
    spinlock_t l = SPINLOCK_INIT;
    bool ok = !spin_is_locked(&l);
    ok = ok && spin_trylock(&l) && spin_is_locked(&l);
    ok = ok && !spin_trylock(&l);
    spin_unlock(&l);
    ok = ok && !spin_is_locked(&l);
    spin_lock(&l);
    ok = ok && spin_is_locked(&l);
    spin_unlock(&l);
    ok = ok && !spin_is_locked(&l);
    check(ok, "spinlock: lock/trylock/unlock", NULL);
}

static void test_breakpoint(void)
{
    __asm__ volatile("int3" : : : "memory");
    check(true, "exception: breakpoint (#BP) returns to caller", NULL);
}

static void test_timer(void)
{
    u64 t0 = pit_ticks();
    u64 spins = 0;
    while (pit_ticks() == t0 && spins < 200000000ULL)
        spins++;
    check(pit_ticks() > t0, "pit timer ticking", "timer interrupt did not fire");
}

static void test_vfs(void)
{
    struct vfs_node *motd = vfs_lookup("/etc/motd");
    u64 size = 0;
    const u8 *data = vfs_file_data(motd, &size);
    bool ok = data && size > 0 && memcmp(data, "QimingOS", 8) == 0;

    struct vfs_node *f = vfs_create_file("/etc/selftest.txt", true);
    char buf[32];
    ok = ok && f != NULL && vfs_write(f, 0, "hello", 5) == 5;
    ok = ok && vfs_read(f, 0, buf, sizeof(buf)) == 5 && memcmp(buf, "hello", 5) == 0;
    ok = ok && vfs_read(f, 2, buf, 3) == 3 && memcmp(buf, "llo", 3) == 0;
    ok = ok && vfs_read(f, 10, buf, sizeof(buf)) == 0;
    ok = ok && vfs_lookup("/no/such/file") == NULL;
    check(ok, "vfs/ramfs: lookup, create, read/write", NULL);
}

static void test_block(void)
{
    struct blockdev *ram = blk_find("ram0");
    struct blockdev *ata = blk_find("ata0");
    bool ok = ram && ram->sector_count == 128 && ram->sector_size == 512;
    if (ok) {
        u8 w[512], r[512];
        for (int i = 0; i < 512; i++)
            w[i] = (u8)(i * 7 + 3);
        ok = blk_write(ram, 127, 1, w) == 0 && blk_read(ram, 127, 1, r) == 0 &&
             memcmp(w, r, 512) == 0;
        ok = ok && blk_read(ram, 128, 1, r) != 0;
    }
    check(ok, "block: ram0 write/read and bounds", NULL);

    if (ata && ata->sector_count > 64) {
        u8 hdr[BLK_SECTOR_SIZE];
        bool aok = blk_read(ata, 64, 1, hdr) == 0 && memcmp(hdr, "QMKB", 4) == 0;
        check(aok, "block: ata0 reads the boot image header", NULL);
    } else {
        kprintf("[SKIP] block: ata0 not attached\n");
    }
}

void selftest_run(void)
{
    st_passed = 0;
    st_failed = 0;

    kprintf("running kernel self-tests...\n");
    test_snprintf();
    test_pmm();
    test_kheap();
    test_kheap_stress();
    test_paging();
    test_paging_high();
    test_vfs();
    test_block();
    test_sched();
    test_spinlock();
    test_breakpoint();
    test_timer();
    kprintf("selftest: %d passed, %d failed\n", st_passed, st_failed);
}
