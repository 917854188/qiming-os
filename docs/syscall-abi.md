# QimingOS Syscall ABI — v1 (draft, subset implemented)

Status: **draft; a subset is implemented.** This file defines the contract
that ring-3 userland and every distribution will program against. As of
2026-12-25 the kernel implements `read`, `write`, `open`, `close`, `stat`,
`fstat`, `lseek`, `openat`, `getcwd`, `chdir`, `getdents64`, `mkdir`,
`unlink`, `rename`, `uname`, `exit`, `fork`, `execve`, `wait4`, `waitpid`,
`getpid`, `kill`, `sigaction`, `sigreturn`, `gettimeofday`, `fchdir`, `pipe`,
`dup2`, `brk`, `mmap`, `munmap`, `ioctl`, `nanosleep` and `sched_yield` for
static ELF64
programs (see the table); every other entry returns `-ENOSYS`. Once v0.1
ships, the user-visible rules here (register convention, numbering, error
encoding) become stable: numbers are only ever added, never reused or changed;
incompatible changes require a new version.

## Calling convention (x86-64)

- Syscall instruction: `syscall` (MSR `LSTAR` points at the kernel entry).
- Syscall number: `RAX`.
- Arguments: `RDI`, `RSI`, `RDX`, `R10`, `R8`, `R9` (up to 6).
- Return: `RAX`. Values in `[-4095, -1]` are negative `errno` values; all
  other values are non-negative results. On error, the kernel does not write
  to user buffers.
- Clobbered by the kernel: `RCX`, `R11` (as per the x86-64 `syscall`
  instruction). All other registers are preserved across the call.
- `RFLAGS` are restored as saved in `R11` (with `IF` and reserved bits per the
  CPU's rules). The kernel returns with interrupts enabled in user mode.
- The user stack is not touched by the kernel; user pointers must be fully
  validated (canonical, mapped, user-accessible, range-checked for overflow)
  and fault handling must never let a bad pointer crash the kernel.

Implementation note (kernel 0.1.0): `syscall` enters through `sysentry.asm`,
which switches to the kernel stack, saves the user registers into the common
trap frame (`cs=0x23`, `ss=0x1B` selectors), runs `syscall_dispatch`, and
returns with `iretq` (`sysret` is reserved as a future optimisation). The
trampoline is entered with `SFMASK=0x700` (interrupts enabled in user mode).
Syscall arguments are passed in `RDI`, `RSI`, `RDX`, `R10`, `R8`, `R9` and the
number in `RAX`; the kernel reads all six argument registers (`execve` and
`wait4` use `R10`; `mmap` uses `R10`, `R8` and `R9`).

## Error numbers (`errno`)

Positive integers returned negated in `RAX`. v1 reserves: `EPERM=1`,
`ENOENT=2`, `ESRCH=3`, `EINTR=4`, `EIO=5`, `E2BIG=7`, `EBADF=9`, `ECHILD=10`,
`EAGAIN=11`, `ENOMEM=12`, `EACCES=13`, `EFAULT=14`, `EBUSY=16`, `EEXIST=17`,
`EXDEV=18`, `ENOTDIR=20`, `EISDIR=21`, `EINVAL=22`, `ENFILE=23`, `EMFILE=24`, `ENOTTY=25`, `ENOSPC=28`,
`ESPIPE=29`, `EROFS=30`, `EPIPE=32`, `ERANGE=34`, `ENAMETOOLONG=36`, `ENOSYS=38`,
`ENOTEMPTY=39`, `ENOTSOCK=88`, `EAFNOSUPPORT=97`, `EADDRINUSE=98`,
`ENETUNREACH=101`, `ECONNRESET=104`, `EISCONN=106`, `ENOTCONN=107`,
`ETIMEDOUT=110`, `ECONNREFUSED=111`, `EHOSTUNREACH=113`.
(Matches the common Linux numbering so ports of existing code stay simple.)

## Syscall table v1

Numbers are frozen once v0.1 is released; entries marked *planned* are the
intended initial set and may still be reordered before that release. Entries
marked **implemented** are live in the kernel today. `include/uapi/qiming/syscall.h`
defines the numbers (`QK_SYS_*`), error numbers (`QK_E*`, returned negated),
open flags (`QK_O_*`), file-type bits (`QK_S_IF*`, including `QK_S_IFIFO` for
pipe descriptors) and `struct qk_timespec { long tv_sec; long tv_nsec; }`.

| # | Name | Signature | Notes |
|---|---|---|---|
| 0 | `read` | `read(fd, buf, len)` | **implemented**: a console fd (default fd 0) reads one line from the console (echoed, edited with backspace/delete, returned with its trailing `\n`, `\r` normalized to `\n`; blocks by yielding while no input is available, returns 0 at end of input, and at most `len` bytes, so bytes past `len` in the line are dropped); a file fd reads up to `len` bytes from its current offset and advances it, returning 0 at end of file; a pipe fd returns up to `len` bytes available in the pipe buffer (the kernel returns at once when it has data, at most 256 bytes per call, and blocks by yielding while the buffer is empty and some writer is open; returns 0 once all write ends are closed); `-EBADF` for a bad or write-only fd, `-EISDIR` for a directory, `-EFAULT` for a bad user buffer |
| 1 | `write` | `write(fd, buf, len)` | **implemented**: writes to a console fd (default fd 1 stdout, fd 2 stderr), a file fd (from the current offset, extending the file, honouring `O_APPEND`) or a pipe fd (up to the free space in the 4 KiB pipe buffer, blocking by yielding while the buffer is full; returns `-EPIPE` if no read end is open); copies the user buffer in 256-byte chunks and returns the bytes written, or `-EFAULT` on an unmapped user buffer (bytes already written are returned if a later chunk faults) |
| 2 | `open` | `open(path, flags, mode)` | **implemented**: flags (`QK_O_*`): access mode `O_RDONLY=0`, `O_WRONLY=1`, `O_RDWR=2` (`O_ACCMODE=3`), plus `O_CREAT=0100`, `O_TRUNC=01000`, `O_APPEND=02000` (octal, matching Linux values); `mode` is ignored; a relative `path` is resolved against the process's current directory; access checks apply the file's owner/group/other mode bits (`r` for read, `w` for write, root bypass; `-EACCES` when denied), creating or truncating needs write+search permission on the parent directory, and a newly created file takes the caller's uid/gid; opening a directory is allowed in read-only mode (for `getdents64`), write flags on it return `-EISDIR`; returns the lowest free fd `0..15` (`-EMFILE` if the process has no free slot), `-ENOENT` if missing without `O_CREAT`, `-ENOTDIR` for a non-directory component, `-EISDIR` for `O_CREAT` on an existing directory, `-ENAMETOOLONG`, `-ENOSPC` if the ramfs cannot create the file, `-EFAULT` on a bad path or `-EINVAL` for an unknown flag bit |
| 3 | `close` | `close(fd)` | **implemented**: closes a file, console or pipe descriptor (ending the process's use of it; a file's current offset is per process, closing a pipe end may wake blocked readers/writers and delivers EOF to readers once the last write end closes); `-EBADF` for an invalid fd; closing 0/1/2 is allowed and makes those descriptors invalid until reopened |
| 4 | `stat` | `stat(path, buf)` | **implemented**: writes `struct qk_stat` (`u64 st_size`, `u32 st_mode`, `u32 st_uid`, `u32 st_gid`, `u32 st_pad`) to `buf`; `st_mode` is `S_IFREG=0100000` or `S_IFDIR=0040000` plus the 12 permission bits (`0755` directories, `0644` files, `/bin/su` 04755), and `st_uid`/`st_gid` are the owner (`0:0` for files created by kernel/root processes); relative paths resolve against the current directory; `-ENOENT`, `-ENOTDIR`, `-ENAMETOOLONG`, `-EFAULT` |
| 5 | `fstat` | `fstat(fd, buf)` | **implemented**: like `stat` for an open fd (a console fd reports `S_IFCHR=0020000`, a pipe fd `S_IFIFO=0010000`, with a zero size); `-EBADF` if the fd is not open; a socket fd reports `S_IFSOCK=0140000` with a zero size |
| 6 | `lseek` | `lseek(fd, off, whence)` | **implemented**: `whence` is `SEEK_SET=0`, `SEEK_CUR=1` or `SEEK_END=2`; `off` may be negative but the resulting offset must be `>= 0`; the offset may be past current end of file (a subsequent write extends the file with zero bytes); returns the new absolute offset; `-EBADF` for a bad fd, `-EINVAL` for a bad `whence` or resulting negative offset, `-ESPIPE` on a console, pipe or socket fd |
| 7 | `mmap` | `mmap(addr, len, prot, flags, fd, off)` | **implemented** (anonymous private mappings only): `flags` must contain `MAP_ANONYMOUS=0x20`, must not contain `MAP_SHARED=0x01`, and may contain `MAP_PRIVATE=0x02` and `MAP_FIXED=0x10`; `fd` must be `-1` and `off` must be 0; `prot` is `PROT_NONE=0` or any of `PROT_READ=1`, `PROT_WRITE=2` (protection is not enforced on x86-64); `len` is rounded up to pages and must be at most 256 MiB; the mapping lives in the window `0x10000000..0x20000000` (32 VMAs per process): `addr` 0 picks the first free gap with a hint when `MAP_FIXED` is absent, and with `MAP_FIXED` the page-aligned `addr` must lie in the window and be unmapped; pages are freshly zero-filled (the mapping is lazily zeroed on first touch or eager, either way reads return zero); returns the start address, or `-ENOMEM` if the window is exhausted, `-EINVAL` for unsupported flags/prot/`fd`/`off` or a bad `MAP_FIXED` address; mappings are copied by `fork` and discarded by `execve`/exit |
| 8 | `munmap` | `munmap(addr, len)` | **implemented**: unmaps the pages of anonymous mappings in `[addr, addr + len)` (rounded to pages; `addr` must be page aligned); parts of a mapping are unmapped and the VMA is trimmed or split, a fully covered VMA is removed, and pages are returned to the physical allocator; returns 0, `-EINVAL` for unaligned `addr` or zero `len`, `-ENOMEM` for addresses outside the mapping window |
| 9 | `brk` | `brk(addr)` | **implemented**: the process heap starts at the end of the loaded image (`brk(0)` returns the current break; the initial break is the page-aligned end of the highest `PT_LOAD` segment); growing maps zero-filled anonymous pages, shrinking returns frames to the physical allocator and a later growth yields freshly zeroed pages; the heap may grow up to `0x7FC000` (just below the user stack): `addr` below the initial break or above that limit fails with `-ENOMEM` and leaves the break unchanged; returns the new break |
| 10 | `exit` | `exit(status)` | **implemented**: terminates the current process; the kernel reaps it, frees its address space and unblocks `wait`; never returns |
| 11 | `fork` | `fork()` | **implemented**: returns the child pid to the parent and 0 to the child; the child's user address space is a page-by-page copy of the parent's and execution resumes after `fork`; returns `-EAGAIN` if the process/thread tables are full or a page cannot be allocated |
| 12 | `execve` | `execve(path, argv, envp)` | **implemented**: loads a static ELF64 image from the ramfs over the current process, builds a fresh address space and user stack carrying `[argc][argv...][NULL][envp NULL]`, and starts at the ELF entry point; `envp` is accepted and ignored (empty); a set-user-ID (`04000`) or set-group-ID (`02000`) file replaces the process uid/gid with the file's owner on `execve` (credentials otherwise persist); returns `-ENOENT` if the file is missing, `-EACCES` if the file is not executable (mode `x`), `-EINVAL` if it is not a loadable ELF64, `-ENOMEM` if image/stack pages cannot be allocated, `-E2BIG` if there are more than 32 arguments, an argument is longer than 127 bytes, or the new stack does not fit; on error the old image keeps running |
| 13 | `wait4` | `wait4(pid, status, options, rusage)` | **implemented**: `pid` is `-1` (any child) or a specific child pid; `options` is 0 or a combination of `QK_WNOHANG` (1), `QK_WUNTRACED` (2) and `QK_WCONTINUED` (8), other bits return `-EINVAL`; `rusage` may be NULL (ignored); blocks (yields) until a child exits (or stops/continues when requested), then stores the POSIX wait status (int) at `status`: `(exit_code & 0xff) << 8` for a normal exit, the signal number for a child killed by a signal (e.g. 11 = SIGSEGV), `(stop_signal << 8) | 0x7f` for a stopped child (only with `QK_WUNTRACED`; the child is not reaped), and `0xffff` when a stopped child was continued (only with `QK_WCONTINUED`; not reaped); `QK_WNOHANG` returns 0 immediately when no child changed state; an exited child is reaped and its pid returned; `status` may be NULL; returns `-ECHILD` if the caller has no matching child, `-EINVAL` for bad `pid`/`options`, `-EFAULT` if `status` cannot be written |
| 14 | `getpid` | `getpid()` | **implemented** |
| 15 | `kill` | `kill(pid, sig)` | **implemented**: `pid` must be a live process (positive; `<= 0` returns `-EINVAL`), `sig` is `0..31` (`QK_SIGHUP=1`..`QK_SIGCHLD=17`); `sig` 0 only probes existence and returns 0, otherwise the signal is queued on the target (`struct proc.pending_signals`); the signal takes effect when the target next returns to ring 3 from a syscall or takes a timer tick: when the target next returns to ring 3 the signal is handled in `proc_check_signals()`: a handler installed with `sigaction()` is entered with the signal number in `RDI` (and returns through `sigreturn()`), `SIG_IGN` drops it, otherwise the default action terminates the process with wait status `128 + sig` (the kernel logs `[signal] pid N (name): killed by signal S`); `SIGCHLD` (posted to the parent when a child exits) is ignored by default; `SIGCONT` clears pending `SIGSTOP`/`SIGTSTP`, wakes a stopped process and marks the child as continued (`wait4(QK_WCONTINUED)` reports `0xffff`); `SIGKILL` also wakes a stopped process; returns 0, `-ESRCH` if no live process has that pid, `-EINVAL` for a bad signal number or pid |
| 16 | `ioctl` | `ioctl(fd, cmd, arg)` | **implemented**: only `TIOCGWINSZ` (`0x5413`) on the console (`fd` 0/1/2 console descriptors) or a descriptor open on `/dev/tty`, `/dev/console`, `/dev/tty0`, `/dev/ttyS0` or `/dev/kbd0`: fills `struct qk_winsize` (`ws_row=25`, `ws_col=80`, `ws_xpixel=0`, `ws_ypixel=0`) at `arg`, returning 0; `-EFAULT` on a bad `arg`; any other request or descriptor returns `-ENOTTY` (`25`) |
| 17 | `dup2` | `dup2(oldfd, newfd)` | **implemented**: makes `newfd` refer to the same open file description as `oldfd` (file, console or pipe; a pipe reference is retained), closing whatever `newfd` referred to before; if `oldfd == newfd` and it is valid nothing changes; returns `newfd`; `-EBADF` for an invalid `oldfd` or an out-of-range `newfd`, `-EINVAL` if `newfd` is negative |
| 18 | `pipe` | `pipe(fds)` | **implemented**: creates a pipe with a 4 KiB buffer and returns two descriptors through the `int fds[2]` user array: `fds[0]` is the read end, `fds[1]` the write end (both read/write capable on the underlying description, but only the respective operation is valid); `-EMFILE` if the process has fewer than two free fds, `-EFAULT` if `fds` cannot be written, `-ENOMEM` if the pipe table is full; pipe data is a kernel buffer shared by all duplicated/inherited descriptors, so `fork` children inherit the pipe ends and closing the last write end makes readers see EOF |
| 19 | `getcwd` | `getcwd(buf, size)` | **implemented**: writes the absolute path of the current directory (without a trailing `/`, root is `/`) plus a NUL terminator to `buf`; returns the length of the path excluding NUL; `-ERANGE` if `size` is too small (or 0), `-EFAULT` on a bad buffer |
| 20 | `chdir` | `chdir(path)` | **implemented**: changes the process's current directory (path relative to the current directory, `/` absolute); the directory is pinned by the VFS node, so removing it is not required; `-ENOENT`, `-ENOTDIR` if not a directory, `-EACCES` if not searchable (mode `x`), `-EFAULT` on a bad path |
| 21 | `mkdir` | `mkdir(path, mode)` | **implemented**: creates a directory in the ramfs (`mode` is ignored, directories are implicit in the VFS paths); a relative path resolves against the current directory; `-EEXIST` if the path already exists, `-EACCES` if the parent directory is not writable/searchable, `-EINVAL` if the parent is not a directory, `-ENOENT` if the parent is missing, `-EROFS` when the parent is on the QFS disk (only files can be created there), `-ENOSPC`/`-ENOMEM` if the ramfs cannot hold it, `-ENAMETOOLONG`, `-EFAULT` on a bad path |
| 22 | `unlink` | `unlink(path)` | **implemented**: removes a file from the ramfs or the QFS disk (`mkdir` does not create QFS directories; QFS entries are files only); the file's storage is freed immediately (`unlink` on a QFS file clears the entry, returns the data blocks to the free map and updates the on-disk table), but a descriptor already open on the file keeps working on the detached node until it is closed; directories are refused with `-EISDIR`; `-EACCES` if the parent directory is not writable/searchable, `-ENOENT` if missing, `-EFAULT`/`-ENAMETOOLONG` on path errors, `-EIO` if the disk write fails |
| 23 | `gettimeofday` | `gettimeofday(tv, tz)` | **implemented**: writes `struct qk_timeval` (`long tv_sec`, `long tv_usec`) sampled from the 100 Hz PIT (`tv_usec` is a multiple of 10000); `tz` is ignored and may be NULL; `tv` NULL returns 0 without writing; `-EFAULT` on a bad `tv` |
| 24 | `nanosleep` | `nanosleep(req, rem)` | **implemented**: `req` is `struct qk_timespec` (nanoseconds rounded up to the 10 ms kernel tick); negative fields or `tv_nsec >= 1e9` return `-EINVAL`; `rem` is ignored; sleeping happens with interrupts enabled |
| 25 | `sched_yield` | `sched_yield()` | **implemented**: yields the current process's time slice |
| 26 | `openat` | `openat(dirfd, path, flags, mode)` | **implemented**: `dirfd` is `AT_FDCWD` (`-100`, meaning the current directory) or an fd open on a directory, in which case a relative path is resolved against that directory; absolute paths ignore `dirfd`; otherwise identical to `open` |
| 27 | `fchdir` | `fchdir(fd)` | **implemented**: `fd` must be open on a directory (open with `open` and `O_RDONLY`); sets the process's current directory to that directory, like `chdir`; `-EBADF` for a bad fd, `-ENOTDIR` for a console, pipe, file or non-directory fd |
| 28 | `waitpid` | `waitpid(pid, status, options)` | **implemented**: convenience alias of `wait4(pid, status, options, NULL)` with the same semantics |
| 29 | `getdents64` | `getdents64(fd, buf, len)` | **implemented**: `fd` must be an open directory; fills `buf` with packed `struct qk_dirent64` records (`u64 d_ino`, `i64 d_off`, `u16 d_reclen`, `u8 d_type`, NUL-terminated `d_name`, header 19 bytes, `d_reclen` padded to 8-byte alignment, `d_type` is `DT_DIR=4`, `DT_REG=8` or `DT_CHR=2`, `d_ino` is an inode-like number derived from the node address); each call returns as many whole records as fit in `len` and advances the directory position, returning 0 when the directory is exhausted; returns `-EBADF` for a bad or non-directory fd, `-EINVAL` if `len` is smaller than one record, `-EFAULT` on a bad buffer |
| 30 | `sigaction` | `sigaction(sig, act, old)` | **implemented**: `sig` is `1..31` except `SIGKILL` (`9`); `act` may be NULL to only query, `old` may be NULL; `struct qk_sigaction { u64 sa_handler; u64 sa_flags; u64 sa_restorer; }`; `sa_handler` is `QK_SIG_DFL` (`0`, default action), `QK_SIG_IGN` (`1`, ignore) or a user function address in `[0x400000, 2^47)` (`void handler(int sig)`); `sa_flags`/`sa_restorer` are accepted and read back as 0; handlers are inherited across `fork` and reset to `SIG_DFL` by `execve`; returns 0, `-EINVAL` for a bad signal or handler address, `-EFAULT` on a bad pointer |
| 31 | `sigreturn` | `sigreturn()` | **implemented**: restores the user register context saved when a handler was entered (the kernel places a frame and a `mov $31,%rax; syscall` trampoline on the user stack; `RAX` is restored to its pre-handler value, so `sigreturn` returns that value); returns `-EINVAL` outside a handler, `-EFAULT` on an unmapped frame |
| 32 | `rename` | `rename(oldpath, newpath)` | **implemented**: renames a file within the same directory on ramfs or QFS1 (the file keeps its contents, `QFS` writes the updated table to disk). An existing destination file is replaced (QFS removes its table entry first); renaming a directory or over a directory returns `-EPERM`/`-EISDIR`; moving across filesystems (ramfs to `/disk` or back) returns `-EXDEV`; relative paths resolve against the current directory; returns 0, `-ENOENT`, `-ENOTDIR`, `-EINVAL`, `-EROFS`, `-EIO` (QFS table write failed, rolled back), `-EFAULT`, `-ENAMETOOLONG` |
| 33 | `uname` | `uname(buf)` | **implemented**: fills `struct qk_utsname` (five 65-byte NUL-terminated fields: `sysname`, `nodename`, `release`, `version`, `machine`) with `QimingOS`, `qiming`, `0.1.0`, `M3 slice 2.3`, `x86_64`; returns 0, `-EFAULT` on a bad or NULL `buf` |
| 34 | `socket` | `socket(domain, type, protocol)` | **implemented**: `domain` must be `QK_AF_INET` (`2`, else `-EAFNOSUPPORT`); `type` is `QK_SOCK_STREAM` (`1`) or `QK_SOCK_DGRAM` (`2`, else `-EINVAL`); `protocol` must be `0`; returns a new descriptor (lowest free fd in `0..15`, `-EMFILE` if the process is full) backed by one of 16 kernel sockets (`-ENOMEM` if they are full) |
| 35 | `bind` | `bind(fd, addr, addrlen)` | **implemented**: `addr` is `struct qk_sockaddr_in` (`u16 sin_family=QK_AF_INET`, `u16 sin_port` network byte order, `u32 sin_addr` network byte order, 8 zero bytes); binds the socket to a local IPv4 address/port (`sin_port=0` picks a free port from `49152..`; conflicts and already-bound sockets return `-EADDRINUSE`, wildcard address `0.0.0.0` is allowed); `-EBADF`/`-ENOTSOCK` on a bad descriptor, `-EAFNOSUPPORT` for other families, `-EINVAL` for a bad length |
| 36 | `connect` | `connect(fd, addr, addrlen)` | **implemented**: for `SOCK_DGRAM` sets the default destination used by `write`; for `SOCK_STREAM` runs a client TCP handshake to the remote address (SYN retried 4 times 500 ms apart, `-ETIMEDOUT` on no reply, `-ECONNREFUSED` on RST, `-ENETUNREACH`/`-EHOSTUNREACH` when ARP fails, `-EISCONN` if already connected); returns 0 on an established connection; only `AF_INET` is supported (`-EAFNOSUPPORT`) |
| 37 | `sendto` | `sendto(fd, buf, len, flags, addr, addrlen)` | **implemented**: `flags` must be 0; on a UDP socket sends one datagram (`len` up to 1472 bytes, else `-EINVAL`) to `addr` when given or to the connected remote address; on a connected TCP socket sends through the stop-and-wait transport (MSS 1400, retried 4 times 500 ms apart) and returns the bytes sent; `-EBADF`/`-ENOTSOCK`, `-ENOTCONN` when no destination is set, `-EFAULT` on bad buffers, `-ENETUNREACH`/`-EHOSTUNREACH` if ARP fails, `-ECONNRESET`/`-ETIMEDOUT` on TCP errors |
| 38 | `recvfrom` | `recvfrom(fd, buf, len, flags, addr, addrlen)` | **implemented**: `flags` must be 0; blocks (yielding, polling the NIC) until data arrives; on a UDP socket copies one datagram (truncated to `len` with the tail discarded) and, when `addr` is non-NULL, stores the source `struct qk_sockaddr_in` and its length in `addrlen`; on a TCP socket returns buffered stream bytes in order and 0 at end of stream (FIN); returns the byte count, `-EBADF`/`-ENOTSOCK`, `-ENOTCONN` if a TCP socket is not connected, `-EFAULT` on bad pointers |
| 39 | `gethostbyname` | `gethostbyname(name, addr)` | **implemented**: resolves a host name to an IPv4 address in network byte order and stores it at `addr` (a 4-byte `u32`): `/etc/hosts` names (packed in the initrd), dotted-quad literals, then a UDP A-record query to the DHCP DNS server (`10.0.2.3` under QEMU slirp, three attempts 700 ms apart, response parser handling name compression and CNAME chains); returns 0, `-EINVAL` for an empty/bad name, `-ENOENT` when the name does not resolve, `-ETIMEDOUT` when no answer arrives, `-ENETUNREACH`/`-EHOSTUNREACH` without a configured network, `-EFAULT` on bad pointers |

| 40 | `listen` | `listen(fd, backlog)` | **implemented**: marks a `SOCK_STREAM` socket as a passive listener (`backlog` is clamped to `1..8`; an unbound socket is auto-bound to a free port); returns 0, `-EBADF`/`-ENOTSOCK` on a bad descriptor, `-EINVAL` for a non-stream or already connected socket |
| 41 | `accept` | `accept(fd, addr, addrlen)` | **implemented**: blocks (yielding, polling the NIC, up to 15 s) until a connection has completed on a listening socket, writes the peer `struct qk_sockaddr_in` to `addr` when non-NULL (`addrlen` is the buffer size, as for `recvfrom`), and returns a new descriptor for that connection; an incoming SYN creates a child connection that replies `SYN|ACK`; returns `-EBADF`/`-ENOTSOCK`, `-EINVAL` if the socket is not listening, `-ETIMEDOUT` after 15 s, `-EMFILE` when descriptors or sockets are exhausted |
| 42 | `getuid` | `getuid()` | **implemented**: returns the calling process's real user id (`0` for root and kernel-started processes) |
| 43 | `getgid` | `getgid()` | **implemented**: returns the calling process's real group id |
| 44 | `setuid` | `setuid(uid)` | **implemented**: root (uid 0) may set any uid `0..65535` (stored as a `u16`); other processes may only pass their current uid, otherwise `-EPERM`; `-EINVAL` for out-of-range values |
| 45 | `setgid` | `setgid(gid)` | **implemented**: like `setuid` for the process group id |
| 46 | `chmod` | `chmod(path, mode)` | **implemented**: sets the 12 permission bits (`mode & 07777`, including set-user-ID/set-group-ID/sticky; other bits `-EINVAL`) of a file or directory; allowed for root or the file owner (`-EPERM` otherwise); device nodes return `-EPERM`; QFS1 stores the mode in its entry table (`-EIO` on a failed table write, rolled back); relative paths resolve against the current directory; `-ENOENT`, `-ENOTDIR`, `-ENAMETOOLONG`, `-EFAULT` |
| 47 | `chown` | `chown(path, uid, gid)` | **implemented**: root only (`-EPERM` otherwise); sets the owner `uid` and group `gid` (`0..65535`, else `-EINVAL`; `-1` in either argument keeps that field); files and directories are allowed, device nodes return `-EPERM`; QFS1 writes the entry table (`-EIO` on failure, rolled back); `-ENOENT`, `-ENOTDIR`, `-ENAMETOOLONG`, `-EFAULT` |

Reserved ranges: numbers `48..63` are kept free for early fixes before v0.1;
`256+` are for future extensions. New syscalls always take the next unused
number and must be documented here in the same PR.

## Permissions and credentials

Each process carries a `uid` and `gid` (root `0:0` for processes started by
the kernel; inherited by `fork` and `execve`). Every VFS node has a 12-bit
mode and an owner. Access checks use the owner bits when `uid` equals the
node's uid, the group bits when `gid` equals the node's gid, otherwise the
other bits; root (uid 0) bypasses read/write/search checks. Directories
default to 0755, files to 0644, `/dev` nodes to 0666; initrd `/bin` and
`/sbin` files are 0755 and `/bin/su` is 04755 (set-user-ID root). `execve`
requires execute permission and applies set-user-ID/set-group-ID bits by
copying the file's owner into the process credentials. `/etc/passwd` (packed
in the initrd) lists `root:x:0:0:root:/root:/bin/sh` and
`user:x:1000:1000:user:/home/user:/bin/sh`; the setuid-root `su` reads it,
calls `setgid` then `setuid` and executes the target command (default
`/bin/sh`).

## File descriptors and paths

- Each process has its own descriptor table with 16 slots (`fd 0..15`), and
  its own open file descriptions (node, flags, current offset); `fork` copies
  the descriptors so that parent and child share the underlying file nodes
  but seek independently, and `execve` keeps descriptors 0..15 open across the
  image replacement.
- On process start and after `execve`, fd 0, 1 and 2 are console descriptors
  (read-only stdin, write-only stdout/stderr); `write(1/2, ...)` and
  `read(0, ...)` go to the serial console, and `dup2` may replace them.
- Paths are absolute (`/...`) or relative to the current directory; `.` and
  `..` components are supported; there are no symlinks, mount points beyond
  `/disk` or file permissions. Path strings are limited to
  `VFS_PATH_MAX = 128` bytes, single path components to `VFS_NAME_MAX = 32`
  bytes; longer paths return `-ENAMETOOLONG`.
- There are two filesystems. The **ramfs** is built from the embedded initrd
  plus files/directories created at runtime (`open(O_CREAT)`, `mkdir`,
  `selftest`); limits: 64 files, 64 KiB per file, `-ENOSPC` when either limit
  is reached, and everything in it is lost on reboot. The **QFS1 disk**
  (`ata1`, `build/data.img`) is mounted at `/disk`; its files live on the disk
  and survive a reboot, and the kernel shell's `mkfs [DEV]` and `mount [DEV]`
  re-format and remount it. QFS directories do not exist (every QFS entry is a
  file in the flat `/disk` directory); creating a directory below `/disk`
  returns `-EROFS`. QFS limits: 64 files, 64 KiB per file, 512 KiB data area
  in the default image (`-ENOSPC` when full). The kernel shell's `ls /disk`,
  `cat /disk/FILE` and the userland `sh`/`ls`/`cat`/`rm`/`mkdir` work on both
  filesystems through the same VFS.
- **Device nodes** live in `/dev` (ramfs directory) and report `S_IFCHR` in
  `stat`/`fstat` and `DT_CHR` (`2`) in `getdents64`: `/dev/null` (writes
  return their length and are discarded, reads return 0), `/dev/zero` (reads
  return zero bytes, writes are discarded), `/dev/console`, `/dev/tty`,
  `/dev/tty0`, `/dev/ttyS0`, `/dev/kbd0` (the console, readable and
  writable), and `/dev/mem` (reads/writes fail with `-EPERM`). `write` on an
  `O_RDONLY` descriptor and `read` on an `O_WRONLY` descriptor fail with
  `-EBADF`; `lseek` returns `-ESPIPE`; `unlink` returns `-EPERM`; `open`
  accepts `O_CREAT`/`O_TRUNC` without effect on an existing device.

## Program image and memory layout

- Static ELF64 `ET_EXEC` executables, `EM_X86_64`, loaded by the kernel
  (`kernel/elf.c`). `PT_LOAD` segments must fall inside the user image window
  `[0x400000, 0x700000)` (a 3 MiB arena; the current build places user
  programs at `0x400000`). `PT_INTERP` / dynamic linking is not supported yet.
- Each process has its own 4-level page table (PML4). The lower half holds the
  user image and stack; entries `256..511` are copied from the kernel PML4 so
  the kernel stays mapped in the higher half (`0xFFFFFFFF80000000+` kernel
  window, `0xFFFFFFFFC0000000+` low physmap, `0xFFFFFF8080000000+` high
  physmap). Kernel pages are supervisor-only (`U/S=0`). `fork` copies the
  mapped user pages; `execve` and process exit free the old address space.
- The user stack is 4 pages (16 KiB) at the top of user space (`RSP` starts at
  `0x800000`). At process entry (`execve`, or a process spawned by the kernel)
  `RSP` points to a 16-byte-aligned frame holding `argc`, the `argv` pointers,
  a NULL terminator and a NULL `envp` terminator, as the SysV ABI expects at
  `_start`. Between the end of the loaded image and the stack lies the heap
  (`brk`, growing up to `0x7FC000`), and `mmap` maps anonymous pages in the
  separate `0x10000000..0x20000000` window; nothing else is mapped. User
  pointers are validated by `copy_from_user` / `copy_to_user` against
  `USER_ADDR_LIMIT = 2^47` and the process page table.
- Syscall entry switches to the per-process kernel stack (`tss.rsp0` /
  `cpu_kstack_top`) and returns to ring 3 via `iretq`. Faults raised in ring 3
  (`#PF`, `#GP`, `#UD`, `#DE`, `#BP`, `#OF`) are delivered as POSIX signals:
  the default action kills only the offending process and the kernel records
  wait status `128 + signal` (e.g. 139 = 128 + SIGSEGV); the shell keeps
  running. Kernel-mode faults are still a kernel panic.
- Programs are started from paths in the VFS (the ramfs at `/` and the QFS1
  disk at `/disk`; see `docs/architecture.md`): at boot the kernel starts
  `/sbin/init` as pid 1 (`proc_spawn_init`), waits for it, and then starts the
  shell; `execve` loads images such as `/bin/sh` by the same loader; the kernel
  shell's `run PATH [ARGS...]` command starts an ELF with an `argv` and waits
  for it. A path without a leading `/` in `execve` is resolved against the
  current directory.
- The embedded kernel programs (`user/init.c` → `/sbin/init`, `user/hello.c` →
  `/bin/hello`, `user/sigtest.c` → `/bin/sigtest` signal/small-syscall checks,
  `user/heaptest.c` → `/bin/heaptest` brk/mmap/munmap checks,
  `user/devtest.c` → `/bin/devtest` `/dev` and `ioctl` checks,
  `user/sighandler.c` → `/bin/sighandler` `sigaction`/Ctrl-C checks,
  `user/jobtest.c` → `/bin/jobtest` stopping-signal and `wait4` option
  checks, `user/socktest.c` → `/bin/socktest` socket-layer checks,
  `user/permtest.c` → `/bin/permtest` permission checks,
  `user/fault.c` crash demo) are linked with `user/user.ld` and embedded in
  the kernel image by `kernel/userprog.asm`; `make` produces
  `build/user/init.elf`, `build/user/hello.elf`, `build/user/sigtest.elf`,
  `build/user/heaptest.elf`, `build/user/devtest.elf`,
  `build/user/sighandler.elf`, `build/user/jobtest.elf`,
  `build/user/socktest.elf`, `build/user/permtest.elf` and
  `build/user/fault.elf`.
  The full userland — `sh`, `echo`, `cat`, `ls`, `rm`, `mkdir`, `kill`, `cp`,
  `touch`, `head` (`-n` lines, `-c` bytes), `tail` (`-n`), `wc`, `grep`,
  `sleep`, `qpm`, `mv`, `uname`, `wget`, `tcpserv`, `id`, `chmod`, `chown`,
  `su` and a tiny freestanding C library — lives in the separate repository
  [qiming-userland](https://github.com/917854188/qiming-userland) and is
  packed into the initrd by `make USERLAND_DIR=../qiming-userland` (the
  default `USERLAND_DIR`); `make` skips it and uses only the embedded
  programs if the directory is absent.
- `include/uapi/qiming/syscall.h` also defines the shared file structures:
  `struct qk_stat { u64 st_size; u32 st_mode; u32 st_pad; }`, the directory
  entry `struct qk_dirent64`, `QK_AT_FDCWD = -100`, `QK_SEEK_*`,
  `QK_DT_*` (`DT_UNKNOWN=0`, `DT_CHR=2`, `DT_DIR=4`, `DT_REG=8`) and `QK_S_IF*`
  constants, `QK_TIOCGWINSZ = 0x5413`, `struct qk_winsize { unsigned short
  ws_row, ws_col, ws_xpixel, ws_ypixel; }`, the memory protection and mapping flags
  (`QK_PROT_NONE=0`, `QK_PROT_READ=1`, `QK_PROT_WRITE=2`, `QK_MAP_SHARED=0x01`,
  `QK_MAP_PRIVATE=0x02`, `QK_MAP_FIXED=0x10`, `QK_MAP_ANONYMOUS=0x20`), the
  signal numbers (`QK_SIGHUP=1` .. `QK_SIGTSTP=20`, including `QK_SIGUSR1=10`,
  `QK_SIGUSR2=12`, `QK_SIGCONT=18`, `QK_SIGSTOP=19`, `QK_SIGTSTP=20`),
  `QK_SIG_DFL`/`QK_SIG_IGN`, the wait4 options `QK_WNOHANG=1`,
  `QK_WUNTRACED=2`, `QK_WCONTINUED=8` and the status macros `QK_WIFEXITED`,
  `QK_WEXITSTATUS`, `QK_WIFSIGNALED`, `QK_WTERMSIG`, `QK_WIFSTOPPED`,
  `QK_WSTOPSIG`, `struct qk_sigaction`, `struct qk_timeval { long tv_sec; long tv_usec; }`
  and `struct qk_utsname` (five 65-byte fields).
  The full device and signal constants are defined in
  `include/uapi/qiming/syscall.h`.
- **Signals**: `kill(pid, sig)` queues a signal on a live process. Before
  returning to ring 3 (syscall return and timer tick) the kernel checks the
  pending mask: a handler installed with `sigaction(sig, act, old)` runs in
  user mode with the signal number in `RDI`; the kernel pushes a saved
  context frame and a `sigreturn` trampoline on the user stack, and
  `sigreturn()` restores the interrupted registers, including `RAX` (which
  is `-EINTR` for `read()` interrupted by Ctrl-C). `QK_SIG_IGN` drops the
  signal; any other signal without a handler terminates the process with
  wait status `128 + sig` (the kernel logs
  `[signal] pid N (name): killed by signal S`); `SIGCHLD` (queued on the
  parent when a child exits) is ignored by default. Only one handler frame
  is active at a time: a signal that arrives while a handler runs stays
  pending until `sigreturn()`. Ctrl-C on the console (`0x03`) echoes `^C` and
  queues `SIGINT` on the process reading the console: `read()` returns
  `-EINTR` and the handler runs (the kernel shell discards the line; the
  userland `sh` ignores `SIGINT` itself so interactive shells survive and
  child commands still die with status 130). Faults in ring 3 (`#PF`, `#GP`,
  `#UD`, `#DE`, `#BP`, `#OF`) act like an unhandled signal: the default
  action kills only the offending process with status `128 + signal`.
  **Job control**: `SIGSTOP` always stops the process (it cannot be caught
  or ignored: `sigaction` rejects it with `-EINVAL`), `SIGTSTP` stops by
  default but a handler or `SIG_IGN` is honoured, and both are cleared and
  the process resumed by `SIGCONT` (`SIGKILL` also wakes a stopped child).
  A stopped process does not run until continued; its parent sees it with
  `wait4(pid, &status, QK_WUNTRACED, NULL)` as status `(signal << 8) | 0x7f`
  (not reaped) and a continued child with `QK_WCONTINUED` as `0xffff`.
  Ctrl-Z (`0x1a`) on the console echoes `^Z`, queues `SIGTSTP` on the
  reading process and makes `read()` return `-EINTR`; the kernel shell
  discards the line, and `sh` turns the stopped foreground command into a
  job (`jobs`/`fg`/`bg`/`&`), ignoring `SIGTSTP` itself.

## User-visible ABI headers

Everything a program may include lives under `include/uapi/` and is installed
to `$(prefix)/include/qiming/`. Kernel-private headers are not part of the ABI.
The ABI covers: syscall numbers and register convention, struct layouts and
values in UAPI headers, `errno` values, ELF64 loading rules, and signal
semantics. It does **not** cover kernel-internal functions, scheduler
behaviour, or on-disk formats (covered by their own docs).

## Compatibility rules

1. Add-only: never change the meaning or number of an existing syscall;
   never change the size/layout of an existing UAPI struct — add a new one.
2. New flags must be ignored by old kernels in a safe way or return `EINVAL`.
3. A breaking change ships under a new ABI version (e.g. syscall entry
   selected at exec time) and is documented here.
4. Distributions and userland libraries may rely on this document and the UAPI
   headers at a given release tag; patches to either require the two-approval
   rule (see GOVERNANCE.md).
