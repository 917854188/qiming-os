/* SPDX-License-Identifier: GPL-2.0-only */
#include "cpu.h"
#include "types.h"
#include "string.h"

/*
 * The boot stage leaves us on a GDT in low memory. Once the identity map is
 * removed, a far return that reloads CS through that GDT would fault, so the
 * kernel installs its own GDT in .rodata, reloads every segment register,
 * and loads a TSS.
 *
 * Layout:
 *   0x00 null
 *   0x08 64-bit code, ring 0
 *   0x10 data, ring 0
 *   0x18 data, ring 3 (selector 0x1B with RPL 3)
 *   0x20 64-bit code, ring 3 (selector 0x23 with RPL 3)
 *   0x28/0x30 TSS descriptor
 *
 * The TSS provides:
 *   - rsp0: the kernel stack for ring 3 -> ring 0 transitions (updated per
 *           thread packet by the scheduler via cpu_set_kernel_stack())
 *   - IST1: a dedicated stack for #DF, so a double fault caused by a bad
 *           kernel stack still has a valid stack to report on.
 */
typedef struct __attribute__((packed)) {
    u16 limit;
    u64 base;
} gdt_desc_t;

typedef struct __attribute__((packed)) {
    u32 reserved0;
    u64 rsp0, rsp1, rsp2;
    u64 reserved1;
    u64 ist[7];
    u64 reserved2;
    u16 reserved3;
    u16 iomap_base;
} tss_t;

static u64 gdt64[7] = {
    0x0000000000000000ULL, /* 0x00: null */
    0x00AF9A000000FFFFULL, /* 0x08: 64-bit code, ring 0 */
    0x00CF92000000FFFFULL, /* 0x10: data, ring 0 */
    0x00CFF2000000FFFFULL, /* 0x18: data, ring 3 (selector 0x1B) */
    0x00AFFA000000FFFFULL, /* 0x20: 64-bit code, ring 3 (selector 0x23) */
    0,                     /* 0x28/0x30: TSS descriptor (filled in at init) */
    0,
};

static tss_t tss __attribute__((aligned(16)));
static u8 df_stack[8192] __attribute__((aligned(16)));

u64 cpu_kstack_top;

void cpu_set_kernel_stack(u64 top)
{
    tss.rsp0 = top;
    cpu_kstack_top = top;
}

void gdt_init(void)
{
    memset(&tss, 0, sizeof(tss));
    /* rsp0 is set by the scheduler (cpu_set_kernel_stack) before any ring 3
     * thread is entered. */
    tss.rsp0 = 0;
    tss.ist[0] = (u64)(uintptr_t)(df_stack + sizeof(df_stack));
    /* No I/O permission bitmap: iomap_base beyond the limit means "deny". */
    tss.iomap_base = (u16)sizeof(tss_t);
    cpu_kstack_top = 0;

    u64 base = (u64)(uintptr_t)&tss;
    u64 limit = sizeof(tss_t) - 1;
    gdt64[5] = (limit & 0xFFFFULL) |
               ((base & 0xFFFFFFULL) << 16) |
               (0x89ULL << 40) | /* present, DPL 0, available 64-bit TSS */
               (((limit >> 16) & 0xFULL) << 48) |
               (((base >> 24) & 0xFFULL) << 56);
    gdt64[6] = base >> 32;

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
        "xorl %%eax, %%eax\n"
        "movw $0x28, %%ax\n"
        "ltr %%ax\n"
        :
        : "m"(gd)
        : "rax", "memory");
}
