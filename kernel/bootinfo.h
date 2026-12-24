/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_BOOTINFO_H
#define QK_BOOTINFO_H

#include "types.h"

#define BOOTINFO_MAGIC 0x31494251u /* bytes "QIB1" */

/* Written by boot/stage2.asm at physical 0x8000. */
typedef struct __attribute__((packed)) {
    u32 magic;
    u32 version;
    u64 kernel_phys;
    u64 kernel_size;
    u64 kernel_entry;
    u64 e820_addr;
    u32 e820_count;
    u32 boot_drive;
} boot_info_t;

#define E820_USABLE 1

typedef struct __attribute__((packed)) {
    u64 base;
    u64 length;
    u32 type;
    u32 acpi_ext;
} e820_entry_t;

#endif /* QK_BOOTINFO_H */
