; SPDX-License-Identifier: GPL-2.0-only
; -----------------------------------------------------------------------------
; QimingOS kernel entry point (64-bit, higher half at 0xFFFFFFFF80100000)
;
; The bootloader has already:
;   - loaded the flat kernel image at physical 0x100000
;   - mapped it at 0xFFFFFFFF80100000
;   - mapped physical memory (0..1 GiB) at 0xFFFFFFFFC0000000 (physmap)
;   - built boot_info at physical 0x8000
; Interrupts are disabled when we arrive here.
; -----------------------------------------------------------------------------
BITS 64

section .text.boot
global _start
extern kernel_main
extern __bss_start
extern __bss_end

_start:
    cli
    cld

    ; use the kernel's own boot stack (in .bss, higher half)
    mov rsp, boot_stack_top

    ; zero the BSS (the flat kernel image does not contain .bss)
    lea rdi, [__bss_start]
    lea rcx, [__bss_end]
    sub rcx, rdi
    xor eax, eax
    rep stosb

    ; boot_info lives at physical 0x8000, reached through the physmap
    mov rdi, 0xFFFFFFFFC0008000
    call kernel_main

.hang:
    cli
    hlt
    jmp .hang

section .bss
align 16
global boot_stack_bottom
global boot_stack_top
boot_stack_bottom:
    resb 32768
boot_stack_top:

section .note.GNU-stack noalloc noexec nowrite progbits
