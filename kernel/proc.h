/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_PROC_H
#define QK_PROC_H

#include "types.h"
#include "idt.h"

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

/* fork(): duplicate the calling process. The child gets its own copy of the
 * user address space and a scheduler thread that resumes from the trap frame
 * `tf` with RAX = 0. Returns the child pid (>= 1) to the parent, or -errno. */
int proc_fork(const trap_frame_t *tf);

/* execve(): resolve `path` to an ELF64 file and replace the calling process's
 * address space and thread trap frame `tf` with it. `uargv` points to the
 * caller's NULL-terminated argument vector (NULL means no arguments; argv[0]
 * defaults to `path`). Returns 0 on success or -errno. */
int proc_execve(const char *path, u64 uargv, trap_frame_t *tf);

/* wait4(): wait for any child of the calling process (pid == -1) or for child
 * `pid` (pid > 0) to exit. Reaps the child and stores its raw exit code (0..255,
 * or 128 + signal) in *raw_status. Returns the child pid or -errno. */
int proc_wait4(int pid, int *raw_status);

/* Copy a NUL-terminated string from user memory into `dst` (at most `max`
 * bytes including the terminator). Returns 0, -QK_EFAULT or -QK_ENAMETOOLONG. */
int copy_string_from_user(char *dst, u64 uva, size_t max);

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
