; SPDX-License-Identifier: GPL-2.0-only
; Embeds the ring-3 init program (build/user/init.elf) into the kernel image.
; The kernel's ELF loader parses this image at run time; nothing here is
; executable kernel code.
bits 64
section .rodata
global user_init_start
global user_init_end

user_init_start:
    incbin "build/user/init.elf"
user_init_end:

section .note.GNU-stack noalloc noexec nowrite progbits
