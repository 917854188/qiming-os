/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_ELF_H
#define QK_ELF_H

#include "types.h"

/* Address window user programs are allowed to load into. */
#define USER_IMAGE_MIN_ADDR 0x400000ULL
#define USER_IMAGE_MAX_ADDR 0x700000ULL

/*
 * Load a static, non-PIE ELF64 executable (ET_EXEC, EM_X86_64) into the user
 * address space `pml4`: maps every PT_LOAD segment as user pages (PF_W ->
 * writable), zero-fills the BSS part and stores the entry point in *entry.
 * Returns 0 on success, or -1 if the image is malformed or cannot be mapped.
 */
int elf_load(u64 *pml4, const u8 *image, u64 size, u64 *entry);

#endif /* QK_ELF_H */
