; SPDX-License-Identifier: GPL-2.0-only
; Embeds the initrd archive and small ring-3 demo programs in the kernel.
; The kernel parses these images at run time; nothing here is executable
; kernel code.
bits 64
section .rodata
global initrd_start
global initrd_end
global user_fault_start
global user_fault_end

initrd_start:
    incbin "build/initrd.img"
initrd_end:

user_fault_start:
    incbin "build/user/fault.elf"
user_fault_end:

section .note.GNU-stack noalloc noexec nowrite progbits
