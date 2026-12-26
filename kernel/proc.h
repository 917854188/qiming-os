/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_PROC_H
#define QK_PROC_H

#include "types.h"
#include "idt.h"
#include <qiming/syscall.h>

#define USER_STACK_TOP   0x800000ULL /* user stack grows down from here */
#define USER_STACK_PAGES 4           /* 16 KiB user stack */
#define USER_ADDR_LIMIT  (1ULL << 47) /* user addresses must be below this */

/* The heap (brk) lives between the end of the loaded image and the bottom of
 * the user stack.  Anonymous mmap() regions are handed out from a separate
 * 256 MiB window above the stack, growing upwards. */
#define USER_HEAP_LIMIT  (USER_STACK_TOP - (u64)USER_STACK_PAGES * 4096)
#define USER_MMAP_BASE   0x10000000ULL
#define USER_MMAP_LIMIT  0x20000000ULL
#define PROC_MAX_VMAS    32

/* One anonymous mmap() region: [start, start + len), page aligned. */
struct qk_vma {
    u64 start;
    u64 len;
    u32 used;
    u32 pad;
};

/* Per-process open file table. File descriptors 0..15 index this table
 * directly.  Descriptors 0, 1 and 2 start out as the console (stdin, stdout,
 * stderr) and may be replaced with dup2(); other descriptors start at 3. */
#define PROC_MAX_FDS 16
struct vfs_node;
struct qk_pipe;
struct qk_sock;

struct qk_file {
    struct vfs_node *node;
    struct qk_pipe *pipe;
    struct qk_sock *sock;
    u64 offset;
    u32 flags;
    u32 used;
    u32 console; /* 1 for the default stdin/stdout/stderr console entries */
    u32 pad;
};

/* Initialize the process table. Call once before spawning processes. */
void proc_init(void);

/* Spawn a ring-3 process from an in-memory ELF64 image. Returns its pid
 * (>= 1) or -1 on failure. Interrupts must be enabled on return. */
int proc_spawn_image(const u8 *image, u64 size);

/* Spawn a ring-3 process from an ELF64 file stored in the VFS
 * (for example "/sbin/init"). */
int proc_spawn_path(const char *path);

/* Like proc_spawn_path(), but pass an argument vector (argc pointers to
 * NUL-terminated strings). With argc == 0 the program starts with its name
 * as argv[0]. */
int proc_spawn_path_argv(const char *path, const char *const *argv, int argc);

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
 * `pid` (pid > 0) to exit, stop or continue.  `options` is a combination of
 * QK_WNOHANG, QK_WUNTRACED and QK_WCONTINUED.  The reaped child pid or -errno
 * is returned; the child's state is stored in *raw_status as:
 *   0..255        normal exit code
 *   256 + signal  killed by signal
 *   -((signal << 8) | 0x7f)  stopped (only with QK_WUNTRACED; child not reaped)
 *   -131071       continued (only with QK_WCONTINUED; child not reaped) */
int proc_wait4(int pid, int *raw_status, int options);

/* Copy a NUL-terminated string from user memory into `dst` (at most `max`
 * bytes including the terminator). Returns 0, -QK_EFAULT or -QK_ENAMETOOLONG. */
int copy_string_from_user(char *dst, u64 uva, size_t max);

/* PID of the calling thread's process, or -1 if the caller is a kernel
 * thread / not inside a process. */
int proc_current_pid(void);

/* Short name of the calling thread's process (never NULL). */
const char *proc_current_name(void);

/* brk(): set the end of the heap to `addr` and return the new break (page
 * frames are allocated zeroed when growing and freed when shrinking).  With
 * addr == 0 the current break is returned unchanged.  Returns the new break
 * or -QK_ENOMEM if `addr` is below the start break or above the heap limit. */
i64 proc_brk(u64 addr);

/* mmap(): create an anonymous private mapping of `len` bytes.  `addr` is a
 * placement hint (honoured only with QK_MAP_FIXED); `fd` must be -1 and
 * `offset` must be 0.  A free gap in [USER_MMAP_BASE, USER_MMAP_LIMIT) is
 * chosen first-fit and zeroed pages are mapped there.  Returns the mapping
 * address or -errno (-EINVAL, -ENOMEM). */
i64 proc_mmap(u64 addr, u64 len, u64 prot, u64 flags, i64 fd, u64 offset);

/* munmap(): unmap and free the pages of [addr, addr + len) within the mmap
 * window and shrink/split/remove the matching VMA entries.  Returns 0 or
 * -errno (-EINVAL, -ENOMEM when a split needs a free VMA slot). */
i64 proc_munmap(u64 addr, u64 len);

/* Send signal `sig` (1..31; 0 only checks that the process exists) to process
 * `pid`. Signals are queued on the target process; the default action of
 * every signal except SIGCHLD is to terminate it (wait4() then reports the
 * child as killed by `sig`). Returns 0 or -errno (-ESRCH, -EINVAL). */
int proc_kill(int pid, int sig);

/* Deliver a pending signal to the calling process. Called on every return to
 * user mode (syscall exit and timer interrupt) with the trap frame that will
 * be restored.  Installs a user handler frame on the user stack when the
 * signal has a handler; never returns if the signal terminates the process. */
void proc_check_signals(trap_frame_t *tf);

/* sigaction(): install (act != NULL) a signal handler and/or report the
 * previous action in *old (old != NULL).  Signals 1..31 except SIGKILL and
 * SIGSTOP can be caught; QK_SIG_DFL and QK_SIG_IGN restore the default /
 * ignore actions.  Returns 0 or -QK_EINVAL. */
int proc_sigaction(int sig, const struct qk_sigaction *act,
                   struct qk_sigaction *old);

/* sigreturn(): restore the user context saved when a signal handler was
 * entered (from proc->sig_frame) into `tf`.  Returns the saved RAX value or
 * -QK_EINVAL / -QK_EFAULT. */
i64 proc_sigreturn(trap_frame_t *tf);

/* Terminate the current process with `status`. Never returns. */
void proc_exit_current(int status) __attribute__((noreturn));

/* Terminate the current process because of signal `sig`: wait4() reports the
 * child as killed by that signal (status == sig), while the kernel status
 * shown by the kernel shell stays 128 + sig.  Never returns. */
void proc_exit_signal(int sig) __attribute__((noreturn));

/* Copy memory to/from the current process's user address space. Return 0 on
 * success or -QK_EFAULT if any page is not a mapped user page. */
int copy_from_user(void *dst, u64 uva, size_t n);
int copy_to_user(u64 uva, const void *src, size_t n);

/* ---- per-process file table and current directory --------------------- */

/* Open file description behind file descriptor `fd` (>= 3) of the calling
 * process, or NULL if the descriptor is invalid or closed. */
struct qk_file *proc_fd_get(int fd);

/* Like proc_fd_get() but also accepts the console/replaced descriptors 0..2. */
struct qk_file *proc_fd_get_any(int fd);

/* Allocate the lowest free file descriptor (>= 3) for `node`. Returns the
 * descriptor or -QK_EMFILE if the table is full. */
int proc_fd_alloc(struct vfs_node *node, u32 flags);

/* Allocate the lowest free file descriptor (>= 3) for the read or write end
 * of a pipe (flags selects QK_O_RDONLY / QK_O_WRONLY). */
int proc_fd_alloc_pipe(struct qk_pipe *pipe, u32 flags);

/* Allocate the lowest free file descriptor (>= 3) for a socket. */
int proc_fd_alloc_sock(struct qk_sock *sock, u32 flags);

/* Close file descriptor `fd` (0..PROC_MAX_FDS-1). Returns 0 or -QK_EBADF. */
int proc_fd_close(int fd);

/* dup2(): make `newfd` refer to the same description as `oldfd`, closing any
 * previous `newfd`. Returns `newfd` or -errno. */
int proc_dup2(int oldfd, int newfd);

/* Current working directory of the calling process (NULL outside a process). */
struct vfs_node *proc_cwd(void);
void proc_set_cwd(struct vfs_node *node);

/* Numeric user/group ids of the calling process (0 = root; 0 outside a
 * process).  setuid()/setgid(): root may switch to any id, other processes
 * may only set the id they already have.  Returns 0 or -EPERM. */
u32 proc_current_uid(void);
u32 proc_current_gid(void);
int proc_set_uid(u32 uid);
int proc_set_gid(u32 gid);

#endif /* QK_PROC_H */
