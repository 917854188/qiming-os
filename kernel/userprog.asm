; SPDX-License-Identifier: GPL-2.0-only
; Embeds small ring-3 programs into the kernel image.
; The kernel's ELF loader parses these images at run time; nothing here is
; executable kernel code.
bits 64
section .rodata
global user_init_start
global user_init_end
global user_fault_start
global user_fault_end

user_init_start:
    incbin "build/user/init.elf"
user_init_end:

user_fault_start:
    incbin "build/user/fault.elf"
user_fault_end:

section .note.GNU-stack noalloc noexec nowrite progbits
