/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_PMM_H
#define QK_PMM_H

#include "types.h"
#include "bootinfo.h"

/*
 * Physical memory manager: one bit per 4 KiB frame, managing up to
 * MAX_PHYS_MEM (4 GiB). Frames above 1 GiB stay reserved until the kernel
 * has extended the physmap (paging_physmap_extend), which happens before
 * any allocation from high memory; low-memory allocations
 * (pmm_alloc_frames_below) are always safe to zero.
 */
void pmm_init(const boot_info_t *bi);

/* Return the physical address of the first frame of the run, or 0 on failure. */
u64 pmm_alloc_frame(void);
u64 pmm_alloc_frames(u64 count);
/* Allocate `count` frames that all lie below `limit_pa` (rounded down to a
 * page boundary). Used for page tables needed before high memory is mapped. */
u64 pmm_alloc_frames_below(u64 count, u64 limit_pa);
/* Allocate one frame at or above `min_pa`; for tests and high-memory users. */
u64 pmm_alloc_frame_above(u64 min_pa);
void pmm_free_frame(u64 pa);
void pmm_free_frames(u64 pa, u64 count);

u64 pmm_total_frames(void);
u64 pmm_free_frames_count(void);
/* Highest physical address of usable RAM found in the firmware map. */
u64 pmm_top_phys(void);

#endif /* QK_PMM_H */
