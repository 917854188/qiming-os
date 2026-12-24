/* SPDX-License-Identifier: GPL-2.0-only */
#include "cpu.h"
#include "types.h"

/*
 * The boot stage leaves us on a GDT in low memory. Once the identity map is
 * removed, a far return that reloads CS through that GDT would fault, so the
 * kernel installs its own GDT in .rodata and reloads every segment register.
 */
typedef struct __attribute__((packed)) {
    u16 limit;
    u64 base;
} gdt_desc_t;

static u64 gdt64[3] = {
    0x0000000000000000ULL, /* null */
    0x00AF9A000000FFFFULL, /* 0x08: 64-bit code, ring 0 */
    0x00CF92000000FFFFULL, /* 0x10: data, ring 0 */
};

void gdt_init(void)
{
    gdt_desc_t gd = {
        (u16)(sizeof(gdt64) - 1),
        (u64)(uintptr_t)&gdt64[0],
    };

    __asm__ volatile(
        "lgdt %0\n"
        "pushq $0x08\n"
        "leaq 1f(%%rip), %%rax\n"
        "pushq %%rax\n"
        "lretq\n"
        "1:\n"
        "movw $0x10, %%ax\n"
        "movw %%ax, %%ds\n"
        "movw %%ax, %%es\n"
        "movw %%ax, %%fs\n"
        "movw %%ax, %%gs\n"
        "movw %%ax, %%ss\n"
        :
        : "m"(gd)
        : "rax", "memory");
}
