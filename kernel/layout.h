/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_LAYOUT_H
#define QK_LAYOUT_H

/*
 * Virtual address layout established by boot/stage2.asm:
 *
 *   0xFFFFFFFF80000000 - 0xFFFFFFFFBFFFFFFF   kernel window (phys 0 .. 1 GiB)
 *       kernel image linked at 0xFFFFFFFF80100000 -> physical 0x100000
 *   0xFFFFFFFFC0000000 - 0xFFFFFFFFFFFFFFFF   low physmap (phys 0 .. 1 GiB)
 *   0xFFFFFF8080000000 - 0xFFFFFF813FFFFFFF   high physmap (phys 0 .. 4 GiB),
 *       populated by paging_physmap_extend() at boot for memory above 1 GiB
 *
 * For the kernel image: phys = vma - 0xFFFFFFFF80000000.
 * Boot protocol v1 guarantees the first 1 GiB at PHYS_BASE; anything above
 * 1 GiB is only reachable through PHYSMAP_HIGH_BASE after the kernel has
 * extended the physmap (see paging.c).
 */
#define KERNEL_WINDOW_BASE 0xFFFFFFFF80000000ULL
#define PHYS_BASE          0xFFFFFFFFC0000000ULL
#define PHYSMAP_SIZE       (1ULL << 30)
#define PHYSMAP_HIGH_BASE  0xFFFFFF8080000000ULL
#define MAX_PHYS_MEM       (4ULL << 30) /* PMM + high physmap limit */

/* PCI MMIO window mapped by the kernel in the shared high half (PML4[511],
 * PDPT[8]) so that device registers stay reachable while a user process is
 * running under its own address space. */
#define PCI_MMIO_BASE      0xFFFFFF8200000000ULL
#define PCI_MMIO_SIZE      (32ULL * 1024ULL)
#define AHCI_MMIO_BASE     (PCI_MMIO_BASE + PCI_MMIO_SIZE)
#define AHCI_MMIO_SIZE     (4ULL * 1024ULL)
#define NVME_MMIO_BASE     (AHCI_MMIO_BASE + AHCI_MMIO_SIZE)
#define NVME_MMIO_SIZE     (16ULL * 1024ULL)

#define KERNEL_LOAD_PHYS   0x100000ULL
#define BOOTINFO_PHYS      0x8000ULL
#define E820_PHYS          0x8100ULL

#define phys_to_virt(pa) ((void *)(((u64)(pa) < PHYSMAP_SIZE) \
    ? (u64)(pa) + PHYS_BASE : (u64)(pa) + PHYSMAP_HIGH_BASE))
#define virt_to_phys(va) (((u64)(va) >= PHYSMAP_HIGH_BASE && \
    (u64)(va) < PHYSMAP_HIGH_BASE + MAX_PHYS_MEM) \
    ? (u64)(va) - PHYSMAP_HIGH_BASE : (u64)(va) - PHYS_BASE)

/* Convert a kernel-image virtual address to its physical address. */
#define kernel_virt_to_phys(va) ((u64)(va) - KERNEL_WINDOW_BASE)

#endif /* QK_LAYOUT_H */
