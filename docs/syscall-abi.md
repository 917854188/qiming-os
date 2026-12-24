# QimingOS Syscall ABI — v1 (draft, subset implemented)

Status: **draft; a subset is implemented.** This file defines the contract
that ring-3 userland and every distribution will program against. As of
2026-12-25 the kernel implements `write`, `exit`, `fork`, `execve`, `wait4`,
`getpid`, `nanosleep` and `sched_yield` for static ELF64 programs (see the
table); every other entry returns `-ENOSYS`. Once v0.1 ships, the user-visible rules here (register
convention, numbering, error encoding) become stable: numbers are only ever
added, never reused or changed; incompatible changes require a new version.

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
number in `RAX`; the current subset uses up to four arguments (`execve` and
`wait4` read their fourth argument from `R10`).

## Error numbers (`errno`)

Positive integers returned negated in `RAX`. v1 reserves: `EPERM=1`,
`ENOENT=2`, `ESRCH=3`, `EINTR=4`, `EIO=5`, `E2BIG=7`, `EBADF=9`, `ECHILD=10`,
`EAGAIN=11`, `ENOMEM=12`, `EACCES=13`, `EFAULT=14`, `EBUSY=16`, `EEXIST=17`,
`ENOTDIR=20`, `EISDIR=21`, `EINVAL=22`, `ENFILE=23`, `EMFILE=24`, `ENOSPC=28`,
`ESPIPE=29`, `EROFS=30`, `ENOSYS=38`, `ENOTEMPTY=39`, `ENAMETOOLONG=36`.
(Matches the common Linux numbering so ports of existing code stay simple.)

## Syscall table v1

Numbers are frozen once v0.1 is released; entries marked *planned* are the
intended initial set and may still be reordered before that release. Entries
marked **implemented** are live in the kernel today. `include/uapi/qiming/syscall.h`
defines the numbers (`QK_SYS_*`), error numbers (`QK_E*`, returned negated),
open flags (`QK_O_*`) and `struct qk_timespec { long tv_sec; long tv_nsec; }`.

| # | Name | Signature | Notes |
|---|---|---|---|
| 0 | `read` | `read(fd, buf, len)` | *planned* |
| 1 | `write` | `write(fd, buf, len)` | **implemented**: `fd` 1 (stdout) or 2 (stderr); copies the user buffer in 256-byte chunks and returns the bytes written, or `-EFAULT` on an unmapped user buffer (bytes already written are returned if a later chunk faults) |
| 2 | `open` | `open(path, flags, mode)` | flags: `O_RDONLY=0`, `O_WRONLY=1`, `O_RDWR=2`, `O_CREAT=0100`, `O_TRUNC=01000`, `O_APPEND=02000` (octal, matching Linux values) |
| 3 | `close` | `close(fd)` | |
| 4 | `stat` | `stat(path, buf)` | struct layout in `include/uapi/stat.h` (to be defined) |
| 5 | `fstat` | `fstat(fd, buf)` | |
| 6 | `lseek` | `lseek(fd, off, whence)` | |
| 7 | `mmap` | `mmap(addr, len, prot, flags, fd, off)` | file-backed and anonymous |
| 8 | `munmap` | `munmap(addr, len)` | |
| 9 | `brk` | `brk(addr)` | returns new break |
| 10 | `exit` | `exit(status)` | **implemented**: terminates the current process; the kernel reaps it, frees its address space and unblocks `wait`; never returns |
| 11 | `fork` | `fork()` | **implemented**: returns the child pid to the parent and 0 to the child; the child's user address space is a page-by-page copy of the parent's and execution resumes after `fork`; returns `-EAGAIN` if the process/thread tables are full or a page cannot be allocated |
| 12 | `execve` | `execve(path, argv, envp)` | **implemented**: loads a static ELF64 image from the ramfs over the current process, builds a fresh address space and user stack carrying `[argc][argv...][NULL][envp NULL]`, and starts at the ELF entry point; `envp` is accepted and ignored (empty); returns `-ENOENT` if the file is missing, `-EINVAL` if it is not a loadable ELF64, `-ENOMEM` if image/stack pages cannot be allocated, `-E2BIG` if there are more than 32 arguments, an argument is longer than 127 bytes, or the new stack does not fit; on error the old image keeps running |
| 13 | `wait4` | `wait4(pid, status, options, rusage)` | **implemented**: `pid` is `-1` (any child) or a specific child pid; `options` must be 0 and `rusage` may be NULL (ignored); blocks (yields) until a child exits, then reaps it and stores the POSIX wait status (int) at `status`: `(exit_code & 0xff) << 8` for a normal exit, the signal number for a child killed by a signal (e.g. 11 = SIGSEGV); `status` may be NULL; returns the reaped pid, `-ECHILD` if the caller has no matching child, `-EINVAL` for bad `pid`/`options`, `-EFAULT` if `status` cannot be written |
| 14 | `getpid` | `getpid()` | **implemented** |
| 15 | `kill` | `kill(pid, sig)` | basic signals only at first |
| 16 | `ioctl` | `ioctl(fd, cmd, arg)` | device-specific, see UAPI headers |
| 17 | `dup2` | `dup2(oldfd, newfd)` | |
| 18 | `pipe` | `pipe(fds)` | |
| 19 | `getcwd` | `getcwd(buf, size)` | |
| 20 | `chdir` | `chdir(path)` | |
| 21 | `mkdir` | `mkdir(path, mode)` | |
| 22 | `unlink` | `unlink(path)` | |
| 23 | `gettimeofday` | `gettimeofday(tv, tz)` | `tz` unused, may be NULL |
| 24 | `nanosleep` | `nanosleep(req, rem)` | **implemented**: `req` is `struct qk_timespec` (nanoseconds rounded up to the 10 ms kernel tick); negative fields or `tv_nsec >= 1e9` return `-EINVAL`; `rem` is ignored; sleeping happens with interrupts enabled |
| 25 | `sched_yield` | `sched_yield()` | **implemented**: yields the current process's time slice |
| 26 | `openat` | `openat(dirfd, path, flags, mode)` | preferred for new code |
| 27 | `fchdir` | `fchdir(fd)` | |
| 28 | `waitpid` | `waitpid(pid, status, options)` | convenience alias of `wait4` |

Reserved ranges: numbers `29..63` are kept free for early fixes before v0.1;
`256+` are for future extensions. New syscalls always take the next unused
number and must be documented here in the same PR.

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
- The user stack is 4 pages (16 KiB) at the top of user space. At process
  entry (`execve`, or a process spawned by the kernel) `RSP` points to a
  16-byte-aligned frame holding `argc`, the `argv` pointers, a NULL terminator
  and a NULL `envp` terminator, as the SysV ABI expects at `_start`. User
  addresses above `0x800000` are never mapped; user pointers are validated by
  `copy_from_user` / `copy_to_user` against `USER_ADDR_LIMIT = 2^47` and the
  process page table.
- Syscall entry switches to the per-process kernel stack (`tss.rsp0` /
  `cpu_kstack_top`) and returns to ring 3 via `iretq`. Faults raised in ring 3
  (`#PF`, `#GP`, `#UD`, `#DE`, `#BP`, `#OF`) are delivered as POSIX signals:
  the default action kills only the offending process and the kernel records
  wait status `128 + signal` (e.g. 139 = 128 + SIGSEGV); the shell keeps
  running. Kernel-mode faults are still a kernel panic.
- Programs are started from paths in the ramfs mounted at `/` (see
  `docs/architecture.md`): at boot the kernel starts `/sbin/init` as pid 1
  (`proc_spawn_init`), waits for it, and then starts the shell; `execve` loads
  images such as `/bin/hello` by the same loader. File syscalls over the ramfs
  (`open`/`read`/`close`/`mkdir` etc.) are not exposed yet and still return
  `-ENOSYS`; `execve` is the only syscall that reads files today.
- The embedded programs (`user/init.c` → `/sbin/init`, `user/hello.c` →
  `/bin/hello`, `user/fault.c` crash demo) are linked with `user/user.ld` and
  embedded in the kernel image by `kernel/userprog.asm`; `make` produces
  `build/user/init.elf`, `build/user/hello.elf` and `build/user/fault.elf`.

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
