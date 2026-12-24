/* SPDX-License-Identifier: GPL-2.0-only */
/* QimingOS kernel linker script
 *
 * The kernel is linked at 0xFFFFFFFF80100000 but loaded at physical 0x100000.
 * The bootloader maps the first GiB both at 0xFFFFFFFF80000000 (kernel window)
 * and at 0xFFFFFFFFC0000000 (physmap), so phys = vma - 0xFFFFFFFF80000000
 * for the kernel image.
 */
OUTPUT_FORMAT(elf64-x86-64)
ENTRY(_start)

KERNEL_VMA = 0xFFFFFFFF80100000;

SECTIONS
{
    . = KERNEL_VMA;
    _kernel_start = .;

    .text : ALIGN(4096)
    {
        KEEP(*(.text.boot))
        *(.text .text.*)
    }

    .rodata : ALIGN(4096)
    {
        *(.rodata .rodata.*)
    }

    .data : ALIGN(4096)
    {
        *(.data .data.*)
    }

    .bss : ALIGN(4096)
    {
        __bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        __bss_end = .;
    }

    _kernel_end = ALIGN(4096);

    /DISCARD/ :
    {
        *(.comment)
        *(.eh_frame*)
        *(.note*)
    }
}
