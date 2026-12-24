; SPDX-License-Identifier: GPL-2.0-only
; QimingOS interrupt entry/exit stubs (x86_64, NASM syntax)
; Frame layout matches trap_frame_t in kernel/idt.h.

bits 64
default rel
section .text

extern isr_dispatch
extern sched_on_irq_exit
extern sched_exit_current

global isr_stub_table
global isr_common
global isr_exit_path
global isr_exit_restore
global thread_exit
global thread_trampoline

%macro ISR_NOERR 1
isr_stub_%1:
    push qword 0            ; fake error code
    push qword %1           ; vector number
    jmp isr_common
%endmacro

%macro ISR_ERR 1
isr_stub_%1:
    push qword %1           ; CPU already pushed the error code
    jmp isr_common
%endmacro

%assign i 0
%rep 49
    %if i == 8 || i == 10 || i == 11 || i == 12 || i == 13 || i == 14 || i == 17 || i == 21 || i == 29 || i == 30
        ISR_ERR i
    %else
        ISR_NOERR i
    %endif
    %assign i i+1
%endrep

isr_stub_table:
%assign i 0
%rep 49
    dq isr_stub_%+i
    %assign i i+1
%endrep

isr_common:
    push rax
    push rcx
    push rdx
    push rbx
    push rbp
    push rsi
    push rdi
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15

    mov rdi, rsp            ; pointer to trap_frame_t
    call isr_dispatch

isr_exit_path:
    mov rdi, rsp
    call sched_on_irq_exit  ; returns rsp of the thread to run
    mov rsp, rax

isr_exit_restore:
    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rdi
    pop rsi
    pop rbp
    pop rbx
    pop rdx
    pop rcx
    pop rax
    add rsp, 16             ; vector + error
    iretq

; Called when a thread's entry function returns.
; sched_exit_current() marks this thread dead and returns the next thread's rsp.
thread_exit:
    cli
    call sched_exit_current
    mov rsp, rax
    jmp isr_exit_restore

; Initial RIP for every new thread created by sched_create().
; The fake trap frame puts the entry function in RDI and IF=1 in RFLAGS.
thread_trampoline:
    sti
    call rdi
    jmp thread_exit

section .note.GNU-stack noalloc noexec nowrite progbits
