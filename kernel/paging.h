/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_PAGING_H
#define QK_PAGING_H

#include "types.h"

#define PTE_PRESENT 1ULL
#define PTE_RW      2ULL
#define PTE_USER    4ULL
#define PTE_PS      0x80ULL

/*
 * The boot stage maps:
 *   physmap at 0xFFFFFFFFC0000000 (2 MiB pages)
 *   kernel window at 0xFFFFFFFF80000000 (2 MiB pages)
 *   an identity map of the low 1 GiB at 0 (2 MiB pages)
 * paging_init() drops the identity mapping. After that all memory access
 * goes through the physmap or the kernel window.
 */
void paging_init(void);

/* Map physical memory above 1 GiB (up to `phys_top`, capped at MAX_PHYS_MEM)
 * into the high physmap window at PHYSMAP_HIGH_BASE (2 MiB pages).
 * Must be called after pmm_init() and before any high frame is touched.
 * Returns false if page-table pages cannot be allocated. */
bool paging_physmap_extend(u64 phys_top);

/* 4 KiB page mapping for the low 512 GiB (PML4[0]) region. Allocates
 * intermediate page tables from the PMM as needed. */
bool paging_map(u64 *pml4, u64 va, u64 pa, u64 flags);
void paging_unmap(u64 *pml4, u64 va);

/* Returns the physical address backing va, or 0 if unmapped. */
u64 paging_translate(u64 *pml4, u64 va);

/* The kernel's own PML4 (virtual address of the page table). */
u64 *paging_kernel_pml4(void);
u64 paging_kernel_pml4_phys(void);

#endif /* QK_PAGING_H */
