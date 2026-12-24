; SPDX-License-Identifier: GPL-2.0-only
; QimingOS system call entry/exit (x86_64 SYSCALL/SYSRET, NASM syntax)
;
; On SYSCALL the CPU has loaded CS = 0x08, SS = 0x10, saved RIP in RCX and
; RFLAGS in R11, and cleared the flags in SFMASK (IF/DF/TF).  We switch to the
; current thread's kernel stack, build the same trap_frame_t that interrupt
; entry builds (so the common interrupt exit path can iretq back to ring 3),
; and call syscall_dispatch(tf).  Syscalls return through isr_exit_path.

bits 64
default rel
section .text

extern syscall_dispatch
extern sched_exit_current
extern isr_exit_path
extern isr_exit_restore
extern cpu_kstack_top

global syscall_entry
global syscall_do_exit

; Vector number used for syscall trap frames (reserved, not an IDT gate).
%define VEC_SYSCALL 0x31

; ---------------------------------------------------------------------------
; syscall_entry: entered from ring 3 with the SYSCALL instruction.
; ---------------------------------------------------------------------------
syscall_entry:
    mov [rel syscall_user_rsp], rsp
    mov rsp, [rel cpu_kstack_top]

    ; Build trap_frame_t from the high end down to the low end:
    ;   ss, rsp, rflags, cs, rip, error, vector, rax, rcx, rdx, rbx, rbp,
    ;   rsi, rdi, r8..r15
    push qword 0x1B                     ; ss  (GDT_USER_DATA)
    push qword [rel syscall_user_rsp]   ; rsp (user stack)
    push r11                            ; rflags
    push qword 0x23                     ; cs  (GDT_USER_CODE)
    push rcx                            ; rip
    push qword 0                        ; error code
    push qword VEC_SYSCALL              ; vector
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

    mov rdi, rsp                        ; pointer to trap_frame_t
    call syscall_dispatch               ; fills tf->rax; may not return
    jmp isr_exit_path                   ; reschedule + iretq

; ---------------------------------------------------------------------------
; syscall_do_exit: terminate the current process from kernel context.
; Called by proc_exit_current() with interrupts disabled; never returns.
; ---------------------------------------------------------------------------
syscall_do_exit:
    cli
    call sched_exit_current             ; returns rsp of the next thread
    mov rsp, rax
    jmp isr_exit_restore

section .bss
align 8
syscall_user_rsp: resq 1

section .note.GNU-stack noalloc noexec nowrite progbits
