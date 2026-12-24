/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_PMM_H
#define QK_PMM_H

#include "types.h"
#include "bootinfo.h"

/*
 * Physical memory manager: one bit per 4 KiB frame, managing up to 1 GiB
 * (the range covered by the boot physmap). 1 = used, 0 = free.
 */
void pmm_init(const boot_info_t *bi);

/* Return the physical address of the first frame of the run, or 0 on failure. */
u64 pmm_alloc_frame(void);
u64 pmm_alloc_frames(u64 count);
void pmm_free_frame(u64 pa);
void pmm_free_frames(u64 pa, u64 count);

u64 pmm_total_frames(void);
u64 pmm_free_frames_count(void);

#endif /* QK_PMM_H */
