# QimingOS Syscall ABI — v1 (planned)

Status: **draft / not yet implemented.** This file defines the contract that
the future ring-3 userland and every distribution will program against.
Once v0.1 ships, the user-visible rules here (register convention, numbering,
error encoding) become stable: numbers are only ever added, never reused or
changed; incompatible changes require a new version.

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

Note: `syscall`/`sysret` save state in MSRs, so the kernel entry must
implement a small trampoline; this draft fixes the user-visible part only.

## Error numbers (`errno`)

Positive integers returned negated in `RAX`. v1 reserves: `EPERM=1`,
`ENOENT=2`, `ESRCH=3`, `EINTR=4`, `EIO=5`, `EBADF=9`, `EAGAIN=11`, `ENOMEM=12`,
`EACCES=13`, `EFAULT=14`, `EBUSY=16`, `EEXIST=17`, `ENOTDIR=20`, `EISDIR=21`,
`EINVAL=22`, `ENFILE=23`, `EMFILE=24`, `ENOSPC=28`, `ESPIPE=29`, `EROFS=30`,
`ENOSYS=38`, `ENOTEMPTY=39`, `ENAMETOOLONG=36`. (Matches the common Linux
numbering so ports of existing code stay simple.)

## Syscall table v1

Numbers are frozen once v0.1 is released; entries marked *planned* are the
intended initial set and may still be reordered before that release.

| # | Name | Signature | Notes |
|---|---|---|---|
| 0 | `read` | `read(fd, buf, len)` | |
| 1 | `write` | `write(fd, buf, len)` | |
| 2 | `open` | `open(path, flags, mode)` | flags: `O_RDONLY=0`, `O_WRONLY=1`, `O_RDWR=2`, `O_CREAT=0100`, `O_TRUNC=01000`, `O_APPEND=02000` (octal, matching Linux values) |
| 3 | `close` | `close(fd)` | |
| 4 | `stat` | `stat(path, buf)` | struct layout in `include/uapi/stat.h` (to be defined) |
| 5 | `fstat` | `fstat(fd, buf)` | |
| 6 | `lseek` | `lseek(fd, off, whence)` | |
| 7 | `mmap` | `mmap(addr, len, prot, flags, fd, off)` | file-backed and anonymous |
| 8 | `munmap` | `munmap(addr, len)` | |
| 9 | `brk` | `brk(addr)` | returns new break |
| 10 | `exit` | `exit(status)` | never returns |
| 11 | `fork` | `fork()` | returns child pid to parent, 0 to child |
| 12 | `execve` | `execve(path, argv, envp)` | ELF64, static first, then dynamic |
| 13 | `wait4` | `wait4(pid, status, options, rusage)` | `rusage` may be NULL |
| 14 | `getpid` | `getpid()` | |
| 15 | `kill` | `kill(pid, sig)` | basic signals only at first |
| 16 | `ioctl` | `ioctl(fd, cmd, arg)` | device-specific, see UAPI headers |
| 17 | `dup2` | `dup2(oldfd, newfd)` | |
| 18 | `pipe` | `pipe(fds)` | |
| 19 | `getcwd` | `getcwd(buf, size)` | |
| 20 | `chdir` | `chdir(path)` | |
| 21 | `mkdir` | `mkdir(path, mode)` | |
| 22 | `unlink` | `unlink(path)` | |
| 23 | `gettimeofday` | `gettimeofday(tv, tz)` | `tz` unused, may be NULL |
| 24 | `nanosleep` | `nanosleep(req, rem)` | |
| 25 | `sched_yield` | `sched_yield()` | |
| 26 | `openat` | `openat(dirfd, path, flags, mode)` | preferred for new code |
| 27 | `fchdir` | `fchdir(fd)` | |
| 28 | `waitpid` | `waitpid(pid, status, options)` | convenience alias of `wait4` |

Reserved ranges: numbers `29..63` are kept free for early fixes before v0.1;
`256+` are for future extensions. New syscalls always take the next unused
number and must be documented here in the same PR.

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
