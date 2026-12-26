/* SPDX-License-Identifier: GPL-2.0-only */
#include "paging.h"
#include "layout.h"
#include "io.h"
#include "pmm.h"
#include "string.h"

/* PML4 built by boot/stage2.asm at physical 0x1000. */
#define BOOT_PML4_PHYS 0x1000ULL

#define ADDR_MASK 0x000FFFFFFFFFF000ULL

static inline u64 *pt_virt(u64 pa)
{
    /* Page-table frames below 1 GiB use the boot physmap, frames above it
     * the high physmap window set up by paging_physmap_extend(). */
    return (u64 *)phys_to_virt(pa);
}

u64 *paging_kernel_pml4(void)
{
    return pt_virt(BOOT_PML4_PHYS);
}

u64 paging_kernel_pml4_phys(void)
{
    return BOOT_PML4_PHYS;
}

void paging_init(void)
{
    u64 *pml4 = paging_kernel_pml4();

    /* Remove the low identity mapping: any stray null-pointer or physical
     * address dereference now faults instead of silently succeeding. */
    pml4[0] = 0;

    /* Flush the TLB (reloading CR3 flushes all non-global entries). */
    write_cr3(BOOT_PML4_PHYS);
}

bool paging_physmap_extend(u64 phys_top)
{
    u64 top = MIN(phys_top, MAX_PHYS_MEM);
    if (top <= PHYSMAP_SIZE)
        return true; /* no RAM above the boot physmap */

    top = ALIGN_UP(top, 1ULL << 21);
    if (top > MAX_PHYS_MEM)
        top = MAX_PHYS_MEM;

    u64 *pml4 = paging_kernel_pml4();
    if (!(pml4[511] & PTE_PRESENT))
        return false;
    u64 *pdpt = pt_virt(pml4[511] & ADDR_MASK);

    /* PHYSMAP_HIGH_BASE is PML4[511], PDPT[2]. Physical 0..1 GiB would be
     * PDPT[2]; we map each GiB g >= 1 at PDPT[2 + g] so that
     * virt = PHYSMAP_HIGH_BASE + phys holds for every mapped frame. */
    u64 ngigs = (top + (1ULL << 30) - 1) >> 30; /* number of 1 GiB chunks */
    for (u64 g = 1; g < ngigs; g++) {
        if (pdpt[2 + g] & PTE_PRESENT)
            return false; /* unexpected: window already in use */
        u64 pd_phys = pmm_alloc_frames_below(1, PHYSMAP_SIZE);
        if (!pd_phys)
            return false;
        u64 *pd = pt_virt(pd_phys);
        u64 base_phys = g << 30;
        for (u64 i = 0; i < 512; i++)
            pd[i] = (base_phys + (i << 21)) | PTE_PRESENT | PTE_RW | PTE_PS;
        pdpt[2 + g] = pd_phys | PTE_PRESENT | PTE_RW;
    }

    write_cr3(paging_kernel_pml4_phys());
    return true;
}

bool paging_map(u64 *pml4, u64 va, u64 pa, u64 flags)
{
    if ((va & 0xFFF) != 0 || (pa & 0xFFF) != 0)
        return false;
    /* User maps live in the low 512 GiB window (PML4[0]); high-half maps
     * are reserved for kernel-owned device windows shared by every address
     * space (for example the PCI MMIO window). */
    if ((va >> 47) != 0 && (va >> 47) != 0x1FFFF)
        return false;
    u64 mid_flags = PTE_PRESENT | PTE_RW | (((va >> 47) == 0) ? PTE_USER : 0);

    u64 *tbl = pml4;
    for (int level = 3; level >= 1; level--) {
        u64 idx = (va >> (12 + 9 * level)) & 0x1FF;
        u64 entry = tbl[idx];
        if (entry & PTE_PRESENT) {
            if (entry & PTE_PS)
                return false; /* a large page already covers this range */
            tbl = pt_virt(entry & ADDR_MASK);
        } else {
            u64 np = pmm_alloc_frame();
            if (!np)
                return false;
            memset(pt_virt(np), 0, PAGE_SIZE);
            tbl[idx] = np | mid_flags;
            tbl = pt_virt(np);
        }
    }

    u64 idx = (va >> 12) & 0x1FF;
    if (tbl[idx] & PTE_PRESENT)
        return false;
    tbl[idx] = pa | flags | PTE_PRESENT;
    invlpg(va);
    return true;
}

void paging_unmap(u64 *pml4, u64 va)
{
    if ((va >> 48) != 0)
        return;

    u64 *tbl = pml4;
    u64 *path[3]; /* entries pointing to PML4 child, PDPT child, PD child */

    for (int level = 3; level >= 1; level--) {
        u64 idx = (va >> (12 + 9 * level)) & 0x1FF;
        u64 entry = tbl[idx];
        if (!(entry & PTE_PRESENT) || (entry & PTE_PS))
            return;
        path[3 - level] = &tbl[idx];
        tbl = pt_virt(entry & ADDR_MASK);
    }

    u64 pidx = (va >> 12) & 0x1FF;
    if (!(tbl[pidx] & PTE_PRESENT))
        return;
    tbl[pidx] = 0;
    invlpg(va);

    /* Free page tables that became empty, bottom-up. */
    for (int lvl = 2; lvl >= 0; lvl--) {
        bool empty = true;
        for (int i = 0; i < 512; i++) {
            if (tbl[i] & PTE_PRESENT) {
                empty = false;
                break;
            }
        }
        if (!empty)
            break;
        u64 pa = *path[lvl] & ADDR_MASK;
        *path[lvl] = 0;
        pmm_free_frame(pa);
        tbl = (lvl > 0) ? pt_virt(*path[lvl - 1] & ADDR_MASK) : NULL;
    }
}

u64 paging_translate_ex(u64 *pml4, u64 va, u64 *flags_out)
{
    u64 *tbl = pml4;
    for (int level = 3; level >= 1; level--) {
        u64 idx = (va >> (12 + 9 * level)) & 0x1FF;
        u64 entry = tbl[idx];
        if (!(entry & PTE_PRESENT))
            return 0;
        if (entry & PTE_PS) {
            u64 base, mask;
            if (level == 1) { /* 2 MiB page */
                base = entry & ADDR_MASK & ~((1ULL << 21) - 1);
                mask = (1ULL << 21) - 1;
            } else { /* 1 GiB page */
                base = entry & ADDR_MASK & ~((1ULL << 30) - 1);
                mask = (1ULL << 30) - 1;
            }
            if (flags_out)
                *flags_out = entry & 0xFFF;
            return base | (va & mask);
        }
        tbl = pt_virt(entry & ADDR_MASK);
    }

    u64 entry = tbl[(va >> 12) & 0x1FF];
    if (!(entry & PTE_PRESENT))
        return 0;
    if (flags_out)
        *flags_out = entry & 0xFFF;
    return (entry & ADDR_MASK) | (va & 0xFFF);
}

u64 paging_translate(u64 *pml4, u64 va)
{
    return paging_translate_ex(pml4, va, NULL);
}

u64 *paging_new_user_space(u64 *phys_out)
{
    u64 pa = pmm_alloc_frame();
    if (!pa)
        return NULL;
    u64 *pml4 = pt_virt(pa);
    memset(pml4, 0, PAGE_SIZE);
    /* Share the kernel half (PML4[256..511]) with the kernel's own PML4;
     * the user half (PML4[0..255]) starts out completely empty. */
    for (int i = 256; i < 512; i++)
        pml4[i] = paging_kernel_pml4()[i];
    if (phys_out)
        *phys_out = pa;
    return pml4;
}

/* level: 3 = PDPT (entry points to a PD or a 1 GiB page)
 *        2 = PD   (entry points to a PT or a 2 MiB page)
 *        1 = PT   (entry points to a 4 KiB data page) */
static void free_user_table(u64 tbl_phys, int level)
{
    u64 *tbl = pt_virt(tbl_phys);
    for (int i = 0; i < 512; i++) {
        u64 e = tbl[i];
        if (!(e & PTE_PRESENT))
            continue;
        if (level == 1) {
            pmm_free_frame(e & ADDR_MASK);
        } else if (e & PTE_PS) {
            /* Large page: release all frames it covers. */
            u64 pages = (level == 2) ? 512ULL : (512ULL * 512ULL);
            pmm_free_frames(e & ADDR_MASK, pages);
        } else {
            free_user_table(e & ADDR_MASK, level - 1);
        }
    }
    pmm_free_frame(tbl_phys);
}

void paging_destroy_user_space(u64 pml4_phys)
{
    u64 *pml4 = pt_virt(pml4_phys);
    for (int i = 0; i < 256; i++) {
        u64 e = pml4[i];
        if (!(e & PTE_PRESENT))
            continue;
        free_user_table(e & ADDR_MASK, 3);
        pml4[i] = 0;
    }
    pmm_free_frame(pml4_phys);
}
