/* SPDX-License-Identifier: GPL-2.0-only */
#include "elf.h"
#include "paging.h"
#include "pmm.h"
#include "layout.h"
#include "string.h"

#define EI_NIDENT 16
#define ELFMAG "\x7f" "ELF"
#define ET_EXEC 2
#define EM_X86_64 62
#define PT_LOAD 1
#define PF_W 0x2

typedef struct {
    u8 e_ident[EI_NIDENT];
    u16 e_type;
    u16 e_machine;
    u32 e_version;
    u64 e_entry;
    u64 e_phoff;
    u64 e_shoff;
    u32 e_flags;
    u16 e_ehsize;
    u16 e_phentsize;
    u16 e_phnum;
    u16 e_shentsize;
    u16 e_shnum;
    u16 e_shstrndx;
} __attribute__((packed)) elf64_ehdr_t;

typedef struct {
    u32 p_type;
    u32 p_flags;
    u64 p_offset;
    u64 p_vaddr;
    u64 p_paddr;
    u64 p_filesz;
    u64 p_memsz;
    u64 p_align;
} __attribute__((packed)) elf64_phdr_t;

int elf_load(u64 *pml4, const u8 *image, u64 size, u64 *entry)
{
    if (size < sizeof(elf64_ehdr_t))
        return -1;
    const elf64_ehdr_t *eh = (const elf64_ehdr_t *)image;

    if (memcmp(eh->e_ident, ELFMAG, 4) != 0)
        return -1;
    if (eh->e_ident[4] != 2 || eh->e_ident[5] != 1) /* ELFCLASS64, little endian */
        return -1;
    if (eh->e_type != ET_EXEC || eh->e_machine != EM_X86_64)
        return -1;
    if (eh->e_phentsize != sizeof(elf64_phdr_t) || eh->e_phnum == 0)
        return -1;
    if (eh->e_phoff > size || (u64)eh->e_phnum * sizeof(elf64_phdr_t) > size - eh->e_phoff)
        return -1;
    if (eh->e_entry < USER_IMAGE_MIN_ADDR || eh->e_entry >= USER_IMAGE_MAX_ADDR)
        return -1;

    const elf64_phdr_t *ph = (const elf64_phdr_t *)(image + eh->e_phoff);
    int loaded = 0;

    for (u16 i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD)
            continue;
        u64 vaddr = ph[i].p_vaddr;
        u64 filesz = ph[i].p_filesz;
        u64 memsz = ph[i].p_memsz;
        u64 off = ph[i].p_offset;

        if (memsz == 0)
            continue;
        if (filesz > memsz)
            return -1;
        if (off > size || filesz > size - off)
            return -1;
        if (vaddr < USER_IMAGE_MIN_ADDR || vaddr >= USER_IMAGE_MAX_ADDR ||
            memsz > USER_IMAGE_MAX_ADDR - vaddr)
            return -1;
        if (vaddr + memsz < vaddr) /* overflow */
            return -1;

        u64 start = ALIGN_DOWN(vaddr, PAGE_SIZE);
        u64 end = ALIGN_UP(vaddr + memsz, PAGE_SIZE);
        u64 flags = PTE_USER | ((ph[i].p_flags & PF_W) ? PTE_RW : 0);

        for (u64 va = start; va < end; va += PAGE_SIZE) {
            if (paging_translate(pml4, va) != 0)
                return -1; /* segments must not share pages */
            u64 pa = pmm_alloc_frame();
            if (!pa)
                return -1;
            u8 *page = (u8 *)phys_to_virt(pa);
            memset(page, 0, PAGE_SIZE);

            /* Bytes of this page covered by the file-backed part. */
            u64 copy_start = MAX(va, vaddr);
            u64 copy_end = MIN(va + PAGE_SIZE, vaddr + filesz);
            if (copy_start < copy_end) {
                u64 page_off = copy_start - va;
                u64 file_off = off + (copy_start - vaddr);
                memcpy(page + page_off, image + file_off, copy_end - copy_start);
            }
            if (!paging_map(pml4, va, pa, flags)) {
                pmm_free_frame(pa);
                return -1;
            }
        }
        loaded = 1;
    }

    if (!loaded)
        return -1;
    /* The entry point must lie in a loaded (mapped) page. */
    if (paging_translate(pml4, eh->e_entry & ~0xFFFULL) == 0)
        return -1;
    *entry = eh->e_entry;
    return 0;
}

u64 elf_image_end(const u8 *image, u64 size)
{
    if (size < sizeof(elf64_ehdr_t))
        return 0;
    const elf64_ehdr_t *eh = (const elf64_ehdr_t *)image;
    if (eh->e_phentsize != sizeof(elf64_phdr_t) || eh->e_phnum == 0)
        return 0;
    if (eh->e_phoff > size || (u64)eh->e_phnum * sizeof(elf64_phdr_t) > size - eh->e_phoff)
        return 0;
    const elf64_phdr_t *ph = (const elf64_phdr_t *)(image + eh->e_phoff);
    u64 end = 0;
    for (u16 i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD || ph[i].p_memsz == 0)
            continue;
        u64 seg_end = ph[i].p_vaddr + ph[i].p_memsz;
        if (seg_end < ph[i].p_vaddr) /* overflow */
            return 0;
        u64 aligned = ALIGN_UP(seg_end, PAGE_SIZE);
        if (aligned > end)
            end = aligned;
    }
    return end;
}
