/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_LAYOUT_H
#define QK_LAYOUT_H

/*
 * Virtual address layout established by boot/stage2.asm:
 *
 *   0xFFFFFFFF80000000 - 0xFFFFFFFFBFFFFFFF   kernel window (phys 0 .. 1 GiB)
 *       kernel image linked at 0xFFFFFFFF80100000 -> physical 0x100000
 *   0xFFFFFFFFC0000000 - 0xFFFFFFFFFFFFFFFF   physmap (phys 0 .. 1 GiB)
 *
 * For the kernel image: phys = vma - 0xFFFFFFFF80000000.
 */
#define KERNEL_WINDOW_BASE 0xFFFFFFFF80000000ULL
#define PHYS_BASE          0xFFFFFFFFC0000000ULL

#define KERNEL_LOAD_PHYS   0x100000ULL
#define BOOTINFO_PHYS      0x8000ULL
#define E820_PHYS          0x8100ULL

/* Size of physical memory visible through the physmap (boot stage 2 limit). */
#define PHYSMAP_SIZE       (1ULL << 30)

#define phys_to_virt(pa) ((void *)((u64)(pa) + PHYS_BASE))
#define virt_to_phys(va) ((u64)(va) - PHYS_BASE)

/* Convert a kernel-image virtual address to its physical address. */
#define kernel_virt_to_phys(va) ((u64)(va) - KERNEL_WINDOW_BASE)

#endif /* QK_LAYOUT_H */
