/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * QimingOS user-space ABI: system call numbers, error numbers and the few
 * structures shared between the kernel and user programs.
 *
 * This header is part of the stable UAPI (see docs/syscall-abi.md).  User
 * programs include it as <qiming/syscall.h>; the kernel includes it too so
 * that there is exactly one definition of every number.
 */
#ifndef QIMING_UAPI_SYSCALL_H
#define QIMING_UAPI_SYSCALL_H

/* Syscall numbers (RAX on entry).  Keep in sync with docs/syscall-abi.md. */
#define QK_SYS_read         0
#define QK_SYS_write        1
#define QK_SYS_open         2
#define QK_SYS_close        3
#define QK_SYS_stat         4
#define QK_SYS_fstat        5
#define QK_SYS_lseek        6
#define QK_SYS_mmap         7
#define QK_SYS_munmap       8
#define QK_SYS_brk          9
#define QK_SYS_exit        10
#define QK_SYS_fork        11
#define QK_SYS_execve      12
#define QK_SYS_wait4       13
#define QK_SYS_getpid      14
#define QK_SYS_kill        15
#define QK_SYS_ioctl       16
#define QK_SYS_dup2        17
#define QK_SYS_pipe        18
#define QK_SYS_getcwd      19
#define QK_SYS_chdir       20
#define QK_SYS_mkdir       21
#define QK_SYS_unlink      22
#define QK_SYS_gettimeofday 23
#define QK_SYS_nanosleep   24
#define QK_SYS_sched_yield 25
#define QK_SYS_openat      26
#define QK_SYS_fchdir      27
#define QK_SYS_waitpid     28

/* Error numbers.  System calls return -errno in RAX when they fail. */
#define QK_EPERM            1
#define QK_ENOENT           2
#define QK_ESRCH            3
#define QK_EINTR            4
#define QK_EIO              5
#define QK_E2BIG            7
#define QK_EBADF            9
#define QK_ECHILD          10
#define QK_EAGAIN          11
#define QK_ENOMEM          12
#define QK_EACCES          13
#define QK_EFAULT          14
#define QK_EBUSY           16
#define QK_EEXIST          17
#define QK_ENOTDIR         20
#define QK_EISDIR          21
#define QK_EINVAL          22
#define QK_ENFILE          23
#define QK_EMFILE          24
#define QK_ENOSPC          28
#define QK_ESPIPE          29
#define QK_EROFS           30
#define QK_ENAMETOOLONG    36
#define QK_ENOSYS          38
#define QK_ENOTEMPTY       39

/* Open flags (planned). */
#define QK_O_RDONLY         0
#define QK_O_WRONLY         1
#define QK_O_RDWR           2
#define QK_O_CREAT       0100
#define QK_O_TRUNC      01000
#define QK_O_APPEND     02000

struct qk_timespec {
    long tv_sec;
    long tv_nsec;
};

#endif /* QIMING_UAPI_SYSCALL_H */
