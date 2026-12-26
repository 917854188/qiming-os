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

; The Makefile passes the real paths through -D so out-of-tree builds
; (BUILD=...) embed their own initrd and fault demo.
%ifndef INITRD_PATH
%define INITRD_PATH "build/initrd.img"
%endif
%ifndef FAULT_PATH
%define FAULT_PATH "build/user/fault.elf"
%endif

initrd_start:
    incbin INITRD_PATH
initrd_end:

user_fault_start:
    incbin FAULT_PATH
user_fault_end:

section .note.GNU-stack noalloc noexec nowrite progbits
