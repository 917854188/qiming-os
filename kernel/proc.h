/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_PROC_H
#define QK_PROC_H

#include "types.h"

#define USER_STACK_TOP   0x800000ULL /* user stack grows down from here */
#define USER_STACK_PAGES 4           /* 16 KiB user stack */
#define USER_ADDR_LIMIT  (1ULL << 47) /* user addresses must be below this */

/* Initialize the process table. Call once before spawning processes. */
void proc_init(void);

/* Spawn a ring-3 process from an in-memory ELF64 image. Returns its pid
 * (>= 1) or -1 on failure. Interrupts must be enabled on return. */
int proc_spawn_image(const u8 *image, u64 size);

/* Spawn a ring-3 process from an ELF64 file stored in the VFS
 * (for example "/sbin/init"). */
int proc_spawn_path(const char *path);

/* Spawn the init program from the ramfs (/sbin/init). */
int proc_spawn_init(void);

/* Spawn the embedded user-mode fault demo (deliberately writes to NULL). */
int proc_spawn_fault(void);

/* Wait for process `pid` to exit, destroy its address space and store its
 * exit status in *status (if non-NULL). Returns 0 on success, -1 on error. */
int proc_wait(int pid, int *status);

/* PID of the calling thread's process, or -1 if the caller is a kernel
 * thread / not inside a process. */
int proc_current_pid(void);

/* Short name of the calling thread's process (never NULL). */
const char *proc_current_name(void);

/* Terminate the current process with `status`. Never returns. */
void proc_exit_current(int status) __attribute__((noreturn));

/* Copy memory to/from the current process's user address space. Return 0 on
 * success or -QK_EFAULT if any page is not a mapped user page. */
int copy_from_user(void *dst, u64 uva, size_t n);
int copy_to_user(u64 uva, const void *src, size_t n);

#endif /* QK_PROC_H */
