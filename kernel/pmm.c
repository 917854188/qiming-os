/* SPDX-License-Identifier: GPL-2.0-only */
#include "pmm.h"
#include "layout.h"
#include "string.h"

#define MAX_FRAMES   (MAX_PHYS_MEM / PAGE_SIZE) /* 4 GiB / 4 KiB */
#define MAX_PHYS     MAX_PHYS_MEM
#define BITMAP_WORDS (MAX_FRAMES / 64)
#define MAX_E820     64

static u64 bitmap[BITMAP_WORDS];
static u64 total_frames;
static u64 free_frames;
static u64 top_phys;

/* Linker-provided end of the kernel image (virtual, kernel window). The BSS
 * is part of this range even though it is not in the flat file on disk. */
extern u8 _kernel_end[];

static inline int bit_get(u64 f)
{
    return (int)((bitmap[f >> 6] >> (f & 63)) & 1ULL);
}

static inline void bit_set(u64 f)
{
    bitmap[f >> 6] |= 1ULL << (f & 63);
}

static inline void bit_clear(u64 f)
{
    bitmap[f >> 6] &= ~(1ULL << (f & 63));
}

/* Mark a byte range as used (reserved). Decrements the free count if needed. */
static void mark_used_range(u64 pa, u64 len)
{
    u64 start = ALIGN_DOWN(pa, PAGE_SIZE) / PAGE_SIZE;
    u64 end = ALIGN_UP(pa + len, PAGE_SIZE) / PAGE_SIZE;
    if (end > MAX_FRAMES)
        end = MAX_FRAMES;
    for (u64 f = start; f < end; f++) {
        if (!bit_get(f)) {
            bit_set(f);
            free_frames--;
        }
    }
}

static void mark_free_range_init(u64 pa, u64 len)
{
    u64 start = ALIGN_UP(pa, PAGE_SIZE) / PAGE_SIZE;
    u64 end = ALIGN_DOWN(pa + len, PAGE_SIZE) / PAGE_SIZE;
    if (start > MAX_FRAMES)
        return;
    if (end > MAX_FRAMES)
        end = MAX_FRAMES;
    for (u64 f = start; f < end; f++) {
        if (bit_get(f)) {
            bit_clear(f);
            free_frames++;
            total_frames++;
        }
    }
}

void pmm_init(const boot_info_t *bi)
{
    /* Start with everything marked used. */
    memset(bitmap, 0xFF, sizeof(bitmap));
    total_frames = 0;
    free_frames = 0;
    top_phys = 0;

    /* Release usable E820 regions below the PMM limit. */
    const e820_entry_t *e820 = (const e820_entry_t *)phys_to_virt(bi->e820_addr);
    u32 count = bi->e820_count;
    if (count > MAX_E820)
        count = MAX_E820;
    for (u32 i = 0; i < count; i++) {
        if (e820[i].type != E820_USABLE)
            continue;
        u64 base = e820[i].base;
        u64 len = e820[i].length;
        if (base >= MAX_PHYS)
            continue;
        if (len > MAX_PHYS - base)
            len = MAX_PHYS - base;
        if (base + len > top_phys)
            top_phys = base + len;
        mark_free_range_init(base, len);
    }

    /* Reserved: low 1 MiB (IVT, BIOS, bootinfo, stage2, bounce buffer). */
    mark_used_range(0, 0x100000);

    /* Reserved: the kernel image itself, up to the linker's _kernel_end.
     * The flat image loaded from disk does not carry .bss, but entry.asm
     * zeroes it and the PMM bitmap, boot stack and console state live there,
     * so the frames covering .bss must never be handed out. */
    u64 kernel_phys_end = (u64)_kernel_end - KERNEL_WINDOW_BASE;
    u64 min_end = bi->kernel_phys + ALIGN_UP(bi->kernel_size, PAGE_SIZE);
    if (kernel_phys_end < min_end)
        kernel_phys_end = min_end;
    mark_used_range(bi->kernel_phys, kernel_phys_end - bi->kernel_phys);
}

/* Find a free run of `count` frames starting at or after `from` and below
 * `limit` (in frames). Returns the start frame or ~0ULL. */
static u64 find_free_run_from(u64 count, u64 from, u64 limit)
{
    if (limit > MAX_FRAMES)
        limit = MAX_FRAMES;
    u64 run = 0;
    u64 start = 0;
    for (u64 f = from; f < limit; f++) {
        if (!bit_get(f)) {
            if (run == 0)
                start = f;
            if (++run == count)
                return start;
        } else {
            run = 0;
        }
    }
    return ~0ULL;
}

static u64 alloc_run(u64 start, u64 count)
{
    for (u64 f = start; f < start + count; f++)
        bit_set(f);
    free_frames -= count;
    /* Zero the fresh frames: kernel memory must never leak old contents. */
    u64 pa = start * PAGE_SIZE;
    memset(phys_to_virt(pa), 0, count * PAGE_SIZE);
    return pa;
}

u64 pmm_alloc_frames(u64 count)
{
    if (count == 0 || count > free_frames)
        return 0;
    u64 start = find_free_run_from(count, 0, MAX_FRAMES);
    if (start == ~0ULL)
        return 0;
    return alloc_run(start, count);
}

u64 pmm_alloc_frame(void)
{
    return pmm_alloc_frames(1);
}

u64 pmm_alloc_frames_below(u64 count, u64 limit_pa)
{
    if (count == 0 || count > free_frames)
        return 0;
    u64 limit_frames = limit_pa / PAGE_SIZE;
    if (limit_frames == 0)
        return 0;
    u64 start = find_free_run_from(count, 0, limit_frames);
    if (start == ~0ULL)
        return 0;
    return alloc_run(start, count);
}

u64 pmm_alloc_frame_above(u64 min_pa)
{
    u64 start = ALIGN_UP(min_pa, PAGE_SIZE) / PAGE_SIZE;
    if (start >= MAX_FRAMES || free_frames == 0)
        return 0;
    for (u64 f = MAX_FRAMES; f-- > start;) {
        if (!bit_get(f)) {
            bit_set(f);
            free_frames--;
            u64 pa = f * PAGE_SIZE;
            memset(phys_to_virt(pa), 0, PAGE_SIZE);
            return pa;
        }
    }
    return 0;
}

void pmm_free_frames(u64 pa, u64 count)
{
    if (pa == 0 || (pa & (PAGE_SIZE - 1)) != 0)
        return;
    u64 start = pa / PAGE_SIZE;
    for (u64 f = start; f < start + count && f < MAX_FRAMES; f++) {
        if (bit_get(f)) {
            bit_clear(f);
            free_frames++;
        }
    }
}

void pmm_free_frame(u64 pa)
{
    pmm_free_frames(pa, 1);
}

u64 pmm_total_frames(void)
{
    return total_frames;
}

u64 pmm_free_frames_count(void)
{
    return free_frames;
}

u64 pmm_top_phys(void)
{
    return top_phys;
}
