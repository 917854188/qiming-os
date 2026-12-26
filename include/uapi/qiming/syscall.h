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
#define QK_SYS_getdents64  29
#define QK_SYS_sigaction   30
#define QK_SYS_sigreturn   31
#define QK_SYS_rename      32
#define QK_SYS_uname       33

#define QK_SYS_socket      34
#define QK_SYS_bind        35
#define QK_SYS_connect     36
#define QK_SYS_sendto      37
#define QK_SYS_recvfrom    38
#define QK_SYS_gethostbyname 39
#define QK_SYS_listen      40
#define QK_SYS_accept      41
#define QK_SYS_getuid      42
#define QK_SYS_getgid      43
#define QK_SYS_setuid      44
#define QK_SYS_setgid      45
#define QK_SYS_chmod       46
#define QK_SYS_chown       47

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
#define QK_EXDEV           18
#define QK_ENOTDIR         20
#define QK_EISDIR          21
#define QK_EINVAL          22
#define QK_ENFILE          23
#define QK_EMFILE          24
#define QK_ENOTTY          25
#define QK_ENOSPC          28
#define QK_ESPIPE          29
#define QK_EROFS           30
#define QK_EPIPE           32
#define QK_ERANGE          34
#define QK_ENAMETOOLONG    36
#define QK_ENOSYS          38
#define QK_ENOTEMPTY       39
#define QK_ENOTSOCK        88
#define QK_EAFNOSUPPORT    97
#define QK_EADDRINUSE      98
#define QK_ENETUNREACH    101
#define QK_ECONNRESET     104
#define QK_EISCONN        106
#define QK_ENOTCONN       107
#define QK_ETIMEDOUT      110
#define QK_ECONNREFUSED   111
#define QK_EHOSTUNREACH   113

/* Open flags.  The two low bits select the access mode (O_RDONLY is 0). */
#define QK_O_RDONLY         0
#define QK_O_WRONLY         1
#define QK_O_RDWR           2
#define QK_O_ACCMODE        3
#define QK_O_CREAT       0100
#define QK_O_TRUNC      01000
#define QK_O_APPEND     02000

/* mmap() protection and mapping flags.  Only anonymous private mappings are
 * supported so far: flags must include QK_MAP_ANONYMOUS, must not include
 * QK_MAP_SHARED, fd must be -1 and offset must be 0. */
#define QK_PROT_NONE  0
#define QK_PROT_READ  1
#define QK_PROT_WRITE 2
#define QK_MAP_SHARED    0x01
#define QK_MAP_PRIVATE   0x02
#define QK_MAP_FIXED     0x10
#define QK_MAP_ANONYMOUS 0x20

/* openat() dirfd meaning "the process's current working directory". */
#define QK_AT_FDCWD (-100)

/* lseek() whence values. */
#define QK_SEEK_SET 0
#define QK_SEEK_CUR 1
#define QK_SEEK_END 2

/* d_type values in struct qk_dirent64. */
#define QK_DT_UNKNOWN 0
#define QK_DT_CHR     2
#define QK_DT_DIR     4
#define QK_DT_REG     8
#define QK_DT_SOCK   12

/* File type bits of st_mode. */
#define QK_S_IFDIR 0040000
#define QK_S_IFREG 0100000
#define QK_S_IFCHR 0020000
#define QK_S_IFIFO 0010000
#define QK_S_IFSOCK 0140000

/* Permission bits of st_mode (the low 12 bits).  setuid/setgid bits are
 * honoured by execve() (M5 slice 5.4). */
#define QK_S_ISUID 04000
#define QK_S_ISGID 02000
#define QK_S_ISVTX 01000
#define QK_S_IRWXU 00700
#define QK_S_IRUSR 00400
#define QK_S_IWUSR 00200
#define QK_S_IXUSR 00100
#define QK_S_IRWXG 00070
#define QK_S_IRGRP 00040
#define QK_S_IWGRP 00020
#define QK_S_IXGRP 00010
#define QK_S_IRWXO 00007
#define QK_S_IROTH 00004
#define QK_S_IWOTH 00002
#define QK_S_IXOTH 00001

/* Signal numbers for kill().  By default every signal except SIGCHLD
 * (ignored) terminates the process; wait4() reports a signalled child as
 * status == signal (not exit_code << 8).  A handler installed with
 * sigaction() runs in user mode with the signal number as its argument and
 * returns through sigreturn(); the interrupted system call may return
 * -QK_EINTR (for example read() on the console after Ctrl-C). */
#define QK_SIGHUP   1
#define QK_SIGINT   2
#define QK_SIGQUIT  3
#define QK_SIGILL   4
#define QK_SIGTRAP  5
#define QK_SIGABRT  6
#define QK_SIGBUS   7
#define QK_SIGFPE   8
#define QK_SIGKILL  9
#define QK_SIGUSR1 10
#define QK_SIGSEGV 11
#define QK_SIGUSR2 12
#define QK_SIGPIPE 13
#define QK_SIGALRM 14
#define QK_SIGTERM 15
#define QK_SIGCHLD 17
#define QK_SIGCONT 18
#define QK_SIGSTOP 19
#define QK_SIGTSTP 20

/* Job control.  A stopped process does not run until it receives SIGCONT
 * (or a fatal signal such as SIGKILL).  SIGSTOP always stops the process
 * and cannot be caught or ignored; SIGTSTP stops it by default (its handler
 * may be ignored or replaced).  A stopped/continued child is reported to
 * its parent with wait4() when QK_WUNTRACED / QK_WCONTINUED is given:
 * stopped -> status == (signal << 8) | 0x7f; continued -> status == 0xffff. */
#define QK_WNOHANG    1
#define QK_WUNTRACED  2
#define QK_WCONTINUED 8

/* wait4() status decoding helpers (posix layout: exit code in bits 8..15,
 * or the terminating/stopping signal number in the low bits, or 0x7f). */
#define QK_WIFEXITED(s)   (((s) & 0x7f) == 0)
#define QK_WEXITSTATUS(s) (((s) >> 8) & 0xff)
#define QK_WIFSIGNALED(s) ((((s) & 0x7f) != 0) && (((s) & 0x7f) != 0x7f))
#define QK_WTERMSIG(s)    ((s) & 0x7f)
#define QK_WIFSTOPPED(s)  (((s) & 0xff) == 0x7f)
#define QK_WSTOPSIG(s)    (((s) >> 8) & 0xff)

/* sigaction() action: handler == QK_SIG_DFL (0) restores the default action,
 * handler == QK_SIG_IGN (1) ignores the signal, anything else is the address
 * of a `void handler(int sig)` function in the process's address space.
 * sa_flags and sa_restorer are accepted and ignored (they read back as 0).
 * Signals are delivered when returning to user mode; a signal that arrives
 * while a handler is running stays pending until the handler returns. */
#define QK_SIG_DFL 0UL
#define QK_SIG_IGN 1UL

struct qk_sigaction {
    unsigned long sa_handler;
    unsigned long sa_flags;
    unsigned long sa_restorer;
};

struct qk_timespec {
    long tv_sec;
    long tv_nsec;
};

/* gettimeofday() result. */
struct qk_timeval {
    long tv_sec;
    long tv_usec;
};

/* ioctl() on a terminal (the console fds 0..2 or /dev/console, /dev/tty,
 * /dev/tty0, /dev/ttyS0): QK_TIOCGWINSZ fills a struct qk_winsize with the
 * 80x25 text-mode geometry. Other descriptors return -QK_ENOTTY. */
#define QK_TIOCGWINSZ 0x5413

struct qk_winsize {
    unsigned short ws_row;
    unsigned short ws_col;
    unsigned short ws_xpixel;
    unsigned short ws_ypixel;
};

/* Entry returned by getdents64(). d_name is a NUL-terminated variable-length
 * string that follows the fixed 19-byte header; d_reclen is the total record
 * length rounded up to 8 bytes. Records are packed back to back. */
struct qk_dirent64 {
    unsigned long long d_ino;
    long long d_off;
    unsigned short d_reclen;
    unsigned char d_type;
    char d_name[];
};

/* uname(33): system identification, the five classic POSIX fields as
 * NUL-terminated strings (up to 64 characters each). */
struct qk_utsname {
    char sysname[65];
    char nodename[65];
    char release[65];
    char version[65];
    char machine[65];
};

/* stat()/fstat() result. */
struct qk_stat {
    unsigned long long st_size;
    unsigned int st_mode;
    unsigned int st_uid;
    unsigned int st_gid;
    unsigned int st_pad;
};

/* Sockets (M5 slice 5.1): IPv4 only, UDP and a minimal TCP client.  Ports
 * and addresses in struct qk_sockaddr_in are in network byte order. */
#define QK_AF_INET     2
#define QK_SOCK_STREAM 1
#define QK_SOCK_DGRAM  2

struct qk_sockaddr_in {
    unsigned short sin_family;
    unsigned short sin_port;
    unsigned int sin_addr;
    unsigned char sin_zero[8];
};

/* gethostbyname(39): resolve a host name (dotted quad, /etc/hosts entry or
 * DNS A record) and write the IPv4 address in network byte order to *addr.
 * Returns 0, -QK_ENOENT when the name does not resolve, -QK_ETIMEDOUT on a
 * DNS timeout, -QK_ENETUNREACH when no network/IP/DNS is configured and
 * -QK_EINVAL for a malformed name. */
int gethostbyname(const char *name, unsigned int *addr);

/* listen(40)/accept(41): turn a SOCK_STREAM socket into a passive TCP
 * listener, then accept incoming connections.  accept() blocks until a
 * connection arrives (15 s timeout), writes the peer address to *addr when
 * addr is non-NULL (addrlen is the value sizeof(struct qk_sockaddr_in), as
 * for recvfrom), and returns a new file descriptor for that connection. */
int listen(int fd, int backlog);
int accept(int fd, struct qk_sockaddr_in *addr, unsigned int addrlen);

/* getuid(42)/getgid(43): numeric user and group id of the calling process
 * (0 is root).  setuid(44)/setgid(45): change them; only root may change
 * to an arbitrary id, other processes may only set the id they already
 * have (there are no saved ids).  chmod(46): change the permission bits of
 * a file (owner or root).  chown(47): change the owner/group of a file
 * (root only); uid or gid of -1 leaves that field unchanged. */
int getuid(void);
int getgid(void);
int setuid(int uid);
int setgid(int gid);
int chmod(const char *path, unsigned int mode);
int chown(const char *path, int uid, int gid);

#endif /* QIMING_UAPI_SYSCALL_H */
