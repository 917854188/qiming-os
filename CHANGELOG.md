# Changelog

All notable user-visible changes are recorded here. The format follows
[Keep a Changelog](https://keepachangelog.com/) and versions follow
[Semantic Versioning](https://semver.org/) on the terms in
`docs/open-source-model.md`.

## [Unreleased]

### Added

- Boot chain: stage1 (INT 13h LBA loader), stage2 (A20, E820, page tables,
  long-mode switch, kernel copy), boot protocol v1 (`QMKB` header, `boot_info`
  at physical `0x8000`).
- Kernel: serial + VGA console, `kprintf`, GDT, IDT/exceptions, 8259 PIC, PIT
  timer, PS/2 keyboard input, E820-derived physical memory allocator, paging
  helpers, kernel heap, preemptive round-robin kernel-thread scheduler, serial
  command shell, in-kernel self-tests.
- Kernel memory (M1): the PMM now manages up to 4 GiB of physical RAM;
  `paging_physmap_extend()` maps RAM above 1 GiB into a high physmap window
  (`PHYSMAP_HIGH_BASE = 0xFFFFFF8080000000`) with 2 MiB pages, so `-m 2048M`
  and larger machines are used fully. New `pmm_alloc_frames_below()` /
  `pmm_alloc_frame_above()` / `pmm_top_phys()` helpers.
- Kernel console/CPU/monitoring (M1): 8 KiB kernel log ring buffer and `dmesg`
  shell command; GDT with TSS and an IST double-fault stack; exception panics
  print the full register frame (RIP/CS/RFLAGS/RSP/SS, error code, CR2, CR3,
  RAX..R15); `fault` command (null write) and `panic` command for exercising
  the exception paths.
- Scheduler/atomics (M1): timer-based `sched_sleep_ms()`/`sched_sleep_ticks()`
  with a `sleeping` thread state and wake-up on PIT ticks; `kernel/spinlock.h`
  atomic spinlocks; `sleep` shell command.
- Heap hardening (M1): `kmalloc` overflow/guard-magic checks, `kfree` range
  and double-free checks, poison fill, and `kheap_validate()`.
- Self-tests (M1): heap failure paths, 64-block heap stress with content
  guards and coalescing, paging map/translate/unmap/remap, high-physmap access
  above 1 GiB, scheduler sleep/wake with timer preemption, spinlock, `#BP`
  breakpoint return; 16 checks total.
- User mode (M2 slice 1): GDT ring-3 selectors (`0x1B` data / `0x23` code)
  and per-process kernel stack (`TSS.rsp0`); per-process page tables with
  higher-half kernel isolation and teardown; static ELF64 loader
  (`kernel/elf.c`); `SYSCALL` entry trampoline (`kernel/sysentry.asm`) with
  `SYSCALL`/`SYSRET` MSRs; process table (`proc.c`, 16 named slots) with
  `proc_spawn_path`, `proc_spawn_fault`, `proc_wait` and
  `copy_from_user`/`copy_to_user`; syscalls `write`, `exit`, `getpid`,
  `nanosleep`, `sched_yield` (others return `-ENOSYS`); embedded ring-3 init
  program (`user/init.c`, built into `build/user/init.elf`); shell command
  `runuser` loads and runs it and reports its exit status. Commit `71df752`
  adds user-mode fault isolation: ring-3 `#PF`, `#GP`,
  `#UD`, `#DE`, `#BP` and `#OF` become POSIX signals via
  `user_fault_signal()` in `kernel/idt.c`; the offending process is killed
  with wait status `128 + signal` and the kernel keeps running (`runfault`
  runs `user/fault.c`, exits 139 = SIGSEGV).
- Process syscalls (M2 slice 1.2): `fork` (duplicates the user address space
  page by page and clones the parent's trap frame with `RAX = 0` for the
  child), `execve` (loads a static ELF64 from the ramfs, builds a fresh
  address space with a user stack carrying `[argc][argv...][NULL][envp NULL]`
  and 16-byte-aligned `RSP`, then switches CR3 and resets the trap frame) and
  `wait4` (waits for a child, reaps it and returns the POSIX wait status:
  `(code & 0xff) << 8` for normal exits, `signal` for killed children). New
  user programs: `/sbin/init` (`user/init.c`, now started automatically by the
  kernel as pid 1 before the shell; forks a child that exits 42, forks a child
  that `execve`s `/bin/hello`, reaps both with `wait4` and exits 0) and
  `/bin/hello` (`user/hello.c`, prints `argc`/`argv[1]`); `runuser` and
  `runfault` keep working after boot init. `MAX_THREADS` = 16, `MAX_PROCS` =
  16; `QK_E2BIG` and `QK_ECHILD` added to the UAPI.
- Filesystem and block layer (M2 slice 1.3): `kernel/vfs.c` — VFS front-end
  with a ramfs mounted at `/` from an embedded initrd in the `QIR1` format
  (`tools/mkinitrd.py`; `/sbin/init`, `/etc/motd`), supporting lookup, create,
  read, write, mkdir and readdir (64 files, 64 KiB each; directories are
  implicit in entry paths); `kernel/blk.c` — block device registry with
  sector-bounds-checked read/write, RAM disk `ram0` (64 KiB, 128 sectors), and
  `kernel/ata.c` — primary-master ATA PIO driver `ata0` (LBA28, 512-byte
  sectors) probed at boot. New shell commands `ls`, `cat`, `lsblk`, `blkread`;
  `proc_spawn_path()` starts ELF programs from the ramfs; `selftest` gains
  ramfs create/read/write/bounds/readdir checks and a block-layer check that
  reads the boot image's `QMKB` header from `ata0` LBA 64.
- UAPI header `include/uapi/qiming/syscall.h`: `QK_SYS_*` numbers (matching
  the v1 draft in `docs/syscall-abi.md`), `QK_E*` errno values, `QK_O_*` open
  flags, `struct qk_timespec`.
- File syscalls (M2 slice 1.4): the ramfs is now reachable from ring 3 —
  `read`, `write` (fd 1/2 console or a file), `open`, `close`, `stat`,
  `fstat`, `lseek`, `openat` (`AT_FDCWD` or a directory fd), `getcwd`,
  `chdir` and `getdents64`; per-process file descriptor tables (16 slots,
  open file descriptions with node, flags and offset, inherited by `fork`)
  and current directories; `struct qk_stat` and `struct qk_dirent64` in the
  UAPI header (plus `QK_ERANGE`, `QK_AT_FDCWD`, `QK_SEEK_*`, `QK_DT_*`,
  `QK_S_IF*`). New shell command `run PATH [ARGS...]` loads an ELF from the
  ramfs with an `argv` and waits for it (`proc_spawn_path_argv`).
- Separate user-space repository
  [qiming-userland](https://github.com/917854188/qiming-userland): `sh`
  (interactive `$ ` prompt and `-c`, builtins `exit`/`cd`/`pwd`/`echo`/`help`,
  `;` sequences, quoting, forking external commands and reporting exit codes
  and signals), `echo`, `cat` and `ls` (`-a`, `-l`, multi-path) on a tiny
  freestanding C library (`syscall` wrappers, `memcpy`/`str*`, `qk_printf`).
  The kernel `Makefile` builds a sibling checkout (`USERLAND_DIR`, default
  `../qiming-userland`) and packs `/bin/sh`, `/bin/echo`, `/bin/cat` and
  `/bin/ls` into the initrd (7 files); CI checks the repository out and builds
  with it. Tested through the `run` command, including a scripted interactive
  `run /bin/sh` session. `sh` also supports `|` pipelines and `<`/`>`/`>>`
  redirections (see the pipe entry below).
- Pipes and redirections (M2 slice 1.5): `pipe` (16 kernel 4 KiB ring buffers
  with reader/writer counts) and `dup2` syscalls; `read`/`write` dispatch on
  console, file and pipe descriptors (pipe read returns the bytes available and
  yields while the buffer is empty with a writer open, EOF when all write ends
  close; pipe write yields while full and returns `-EPIPE` without readers);
  per-process `struct qk_file` holds a pipe reference that `fork`/`dup2`
  retain and `close`/exit release; `QK_EPIPE` and `QK_S_IFIFO` added to the
  UAPI header; `/sbin/init` now also runs a pipe demo (`fork` + `dup2` of the
  write end + `execve("/bin/echo")`, parent reads `hello via pipe` and reaps
  the child), so the init demo consumes pids 2, 3 and 4. `qiming-userland`'s
  `sh` gained `|` pipelines (up to four stages), `<`/`>`/`>>` redirections,
  and keeps builtins in the shell process for simple commands.
- Persistent QFS1 filesystem (M2 slice 1.6 / early M3): `kernel/qfs.c` + `qfs.h`
  implement a small read-write filesystem on the second IDE disk (`ata1`,
  `build/data.img`, 512 KiB data area). On disk: LBA 0 superblock (`QFS1`,
  version 1, 512-byte blocks, table at LBA 1, data from LBA 9, 64 entries),
  a 64-entry × 64-byte directory table on LBA 1–8, and files up to 64 KiB.
  The VFS gained a `backend` field (`VFS_BACKEND_RAM`/`VFS_BACKEND_QFS`),
  `vfs_ensure_dir()`, `vfs_add_file()`, `vfs_mkdir_from()` and
  `vfs_unlink_from()`; `/disk` is created at boot and QFS files are loaded
  into the VFS; writes truncate/rewrite the on-disk blocks with ATA PIO
  `ata_write` + `FLUSH`. New syscalls `mkdir` (ramfs; `-EROFS` on QFS) and
  `unlink` (ramfs or QFS; directories are refused with `-EISDIR`); new shell
  commands `mkfs [DEV]` and `mount [DEV]`; `tools/mkfs.py` builds the data
  image and the top-level `Makefile` depends on it and attaches it to
  `make run` as the second IDE drive. New `qiming-userland` programs `rm` and
  `mkdir` (using `unlink`/`mkdir`), packed as `/bin/rm` and `/bin/mkdir`.
  Files under `/disk` survive a reboot; the test suite checks it with a
  second QEMU session on the same data image.
- Signals and small syscalls (M2 slice 1.7): `kill(pid, sig)` queues a signal
  on another process (`pending_signals` in `struct proc`); signals take effect
  on the way back to ring 3 from a syscall (`syscall_dispatch`) or on the timer
  tick (`isr_dispatch`), where `proc_check_signals()` terminates the process
  with wait status `128 + signal` and prints `[signal] pid N (name): killed by
  signal S (status 128+S)`; exiting children post `SIGCHLD` to their parent
  (currently ignored); the default action is termination (no handlers yet),
  `kill(pid, 0)` probes for a live process (UAPI: `QK_SIGHUP`..`QK_SIGCHLD`,
  `struct qk_timeval`). New syscalls `gettimeofday` (wall-clock sample from the
  100 Hz PIT), `fchdir` (directory fd becomes the cwd) and `waitpid` (alias of
  `wait4`); new embedded program `/bin/sigtest` (`user/sigtest.c`: checks
  SIGTERM/SIGUSR1 kills, `waitpid` status 1792, `-ESRCH` and signal-0 probes,
  `fchdir` to `/etc`, `gettimeofday`); new `qiming-userland` program `kill`
  (`kill [-SIGNAL] PID...`, `--list`) and `qk_strerror` now knows `ESRCH`.
- Heap and anonymous mappings (M2 slice 1.8): `brk` grows the process heap
  from the page-aligned end of the loaded image (`elf_image_end()`) up to
  `0x7FC000` just below the user stack, mapping zero-filled pages on growth
  and returning frames on shrink; `mmap` creates anonymous private mappings
  (`MAP_ANONYMOUS`, optional `MAP_FIXED`, `fd=-1`, `offset=0`, `PROT_*` flags,
  at most 256 MiB) in the `0x10000000..0x20000000` window tracked by 32
  `struct qk_vma` entries per process (first-fit gap search, zero-filled
  pages); `munmap` unmaps, trims, splits or removes VMAs and frees the pages;
  mappings and the break are copied by `fork`, reset by `execve` and released
  on exit. The syscall dispatcher now passes all six argument registers
  (`RDI`, `RSI`, `RDX`, `R10`, `R8`, `R9`; `mmap` reads five of them).
  New embedded program `/bin/heaptest` (`user/heaptest.c`, 11 checks: initial
  break alignment, zero-filled growth, read-back, shrink/regrow, `-ENOMEM`
  below the start, anonymous mapping, non-overlap, hole reuse, `-EINVAL`
  arguments, a child faulting on an unmapped page with SIGSEGV, heap
  copy-on-fork); new `qiming-userland` wrappers `qk_brk`, `qk_mmap`,
  `qk_munmap` and a six-argument `qk_syscall6`.
- Userland coreutils (M2 slice 1.9): six more freestanding programs in
  `qiming-userland`, written on the existing system calls — `cp` (copy a file
  through a 512-byte buffer, creating or truncating the destination),
  `touch` (create empty files), `head [-n N]` (first lines, `-n N`/`-nN`/`-N`
  forms, multi-file `==> NAME <==` headers, stdin by default), `wc [-lwc]`
  (lines/words/bytes, multi-file totals), `grep [-vn] PATTERN [FILE...]`
  (substring line matching, exit 0/1/2, `--` option terminator) and
  `sleep SECONDS...` (`qk_nanosleep`), all with `usage:`/`name: error`
  diagnostics. `PROGS` is now the 13 tools
  `sh echo cat ls rm mkdir kill cp touch head wc grep sleep`.
- Package manager prototype (M3 slice 2.0 / `qpm`): `tools/mkpkg.py` builds a
  demo repository under `/repo` in the initrd — `index.json` (format 1,
  package `hello` 1.0.0, arch x86_64, `sha256` of the `.qpk`,
  `payload_sha256`, size) and `pool/hello/hello-1.0.0-x86_64.qpk`, a POSIX
  ustar archive with `meta.json` first and
  `payload/{usr/bin/qhello,usr/share/qhello.txt}` (the installed `qhello` is
  the embedded `/bin/hello` ELF). New userland program
  `qpm [-r REPO] list|info NAME|install NAME|remove NAME`
  (`qiming-userland/programs/qpm.c`): parses the index, verifies the SHA-256
  of the `.qpk` against the index and the `payload_sha256` from `meta.json`,
  checks every ustar header checksum and `meta.json` name, rejects unsafe
  member paths (absolute, `.`, `..`), creates directories under the ramfs
  root, installs the payload files, records `NAME VERSION` in
  `/var/lib/qpm/installed` and the file list in `/var/lib/qpm/NAME.files`;
  `remove` unlinks the recorded files and updates the records. Uncompressed
  ustar archives and local directory repositories are supported; gzip, HTTP
  repositories, signatures, dependency resolution and install scripts are
  still to come. `qpm` is the 14th userland program.
  Implementation fix: the file-list record path was first built as
  `/var/lib/qpm/NAME/.files` (the `make_path` helper inserted a `/` before the
  `.files` suffix); the suffix is now part of the file name.
- Device nodes and `ioctl` (M3 slice 2.1): new VFS node types
  `VFS_TYPE_DEV` / `VFS_BACKEND_DEV` with a `dev` field, created by
  `vfs_dev_init()` at boot under `/dev`: `/dev/null`, `/dev/zero`,
  `/dev/console`, `/dev/tty`, `/dev/tty0`, `/dev/ttyS0`, `/dev/kbd0`
  (console aliases) and `/dev/mem`. `/dev/null` discards writes and reads EOF,
  `/dev/zero` returns zero bytes and discards writes, the console aliases read
  and write the serial console, `/dev/mem` rejects reads/writes with `-EPERM`,
  device nodes report `S_IFCHR` in `stat`/`fstat` with `d_type = DT_CHR` in
  `getdents64`, refuse writes on an `O_RDONLY` descriptor (and reads on an
  `O_WRONLY` one) with `-EBADF`, return `-ESPIPE` from `lseek` and `-EPERM`
  from `unlink`. New `ioctl(fd, cmd, arg)` syscall: `TIOCGWINSZ` (`0x5413`)
  on the console or `/dev/tty` fills `struct qk_winsize` with 80x25, every
  other descriptor or request fails with `-ENOTTY` (`25`). The console line
  reader moved into `console_read_user()`. Userland `head` gained `-c COUNT`
  (first bytes; `head -c 16 /dev/zero` works), `qk_ioctl()` wrapper, and
  `ENOTTY` in `qk_strerror`. New embedded `/bin/devtest` (11 checks, no
  libc): `/dev/null`, `/dev/zero`, `/dev/tty`, `/dev/mem`, `stat`, access
  modes, `unlink`, `lseek` and `ioctl`. `qiming-userland` now has 14
  programs.
- Signal handlers and Ctrl-C (M3 slice 2.2): new syscalls `sigaction` (30)
  and `sigreturn` (31). `struct proc` gained `sig_handlers[32]` and
  `sig_frame`; `sigaction(sig, act, old)` installs `QK_SIG_DFL` (0),
  `QK_SIG_IGN` (1, used for `SIGINT` by `sh`) or a user handler
  (`void handler(int sig)`) for signals 1..31 except `SIGKILL`, and reports
  the previous action; handlers are inherited across `fork` and reset by
  `execve`. `proc_check_signals(tf)` now takes the trap frame and, for a
  handled signal, pushes `struct sigframe` (21 saved registers), a 9-byte
  `mov $31,%rax; syscall` trampoline and a return slot on the user stack
  (16-byte aligned, `RSP % 16 == 8` at handler entry), sets `RIP`/`RDI`/
  `RSP`, and `sigreturn` restores the saved context (including `RAX`, so an
  interrupted `read` returns `-EINTR`). Only one handler frame is active at
  a time; other signals stay pending until `sigreturn`. `QK_SIGUSR2=12` was
  added to the UAPI. Ctrl-C (`0x03`) in `console_read_user()` echoes `^C`,
  queues `SIGINT` on the reading process and returns `-EINTR`; the kernel
  shell discards the line and reprompts; interactive and `-c` `sh` ignore
  `SIGINT`, and the interactive prompt reprompts with `$ ` when a read is
  interrupted (partial input discarded). New embedded `/bin/sighandler` (no
  libc, 4 checks plus a `-c` Ctrl-C mode): handler runs and `sigreturn`
  resumes a spinning child (exit 42), `SIG_IGN` survives `SIGUSR2` (exit
  5), an unhandled `SIGTERM` still terminates (status 15), `sigaction`
  queries the old action and restores `SIG_DFL`; `sighandler -c` waits for
  Ctrl-C and checks that the handler ran and `read` returned `-EINTR`.
  `qiming-userland` gained `qk_sigaction`/`qk_sigreturn` wrappers and
  `qk_strerror` maps `-EINTR` to "interrupted system call".
- `rename` and `uname` syscalls, `mv`/`uname`/`tail` utilities (M3 slice
  2.3): new syscalls `rename` (32) and `uname` (33, `struct qk_utsname` with
  65-byte `sysname`, `nodename`, `release`, `version` and `machine` fields;
  the kernel reports `QimingOS`, `qiming`, `0.1.0`, `M3 slice 2.3`,
  `x86_64`) and errno `EXDEV` (18). `vfs_rename_from()` and
  `qfs_file_rename()` rename files on ramfs and QFS1 (same parent, an
  existing destination file is replaced, cross-filesystem moves return
  `-EXDEV`, directories `-EPERM`). `qiming-userland` gained `mv` (rename
  with a copy + unlink fallback on `-EXDEV`), `uname [-asnrvm]` and
  `tail [-n COUNT] [FILE...]` (17 programs). ATA PIO writes were hardened
  (`ata_rw`: 400 ns delays via the alternate status port, waits for BSY to
  clear after each sector, `FLUSH CACHE` retries and a soft-reset retry per
  sector); `qfs.c` now rolls back the in-memory table when `table_store()`
  fails so a failed write never leaves a phantom entry on disk.
- Job control: stopping signals and `sh` jobs (M3 slice 2.4): new UAPI
  constants `QK_SIGCONT=18`, `QK_SIGSTOP=19`, `QK_SIGTSTP=20`, the wait4
  option flags `QK_WNOHANG=1`, `QK_WUNTRACED=2`, `QK_WCONTINUED=8` and the
  status decoding macros `QK_WIFEXITED`/`QK_WEXITSTATUS`/`QK_WIFSIGNALED`/
  `QK_WTERMSIG`/`QK_WIFSTOPPED`/`QK_WSTOPSIG`. `struct proc` gained
  `term_signal`, `stopped`, `stop_signal`, `stop_report` and `cont_report`;
  `proc_check_signals()` stops a process on `SIGSTOP` (never catchable or
  ignorable: `sigaction` rejects it with `-EINVAL`) or on default `SIGTSTP`
  (a handler or `SIG_IGN` is honoured), parking it in `sched_sleep_ticks(1)`
  until `SIGCONT` (which clears pending `SIGSTOP`/`SIGTSTP` and marks the
  child as continued) or `SIGKILL` (which also wakes a stopped process).
  `proc_exit_signal(sig)` records the terminating signal separately from the
  exit code so `wait4()` reports a killed child as the signal number while
  the kernel shell still shows `128 + signal`; a child whose parent is gone
  is reaped immediately at exit (no orphan zombies). `proc_wait4(pid, status,
  options)` honours `WNOHANG` (returns 0 while nothing changed), `WUNTRACED`
  (reports a stopped child as `(signal << 8) | 0x7f` without reaping it) and
  `WCONTINUED` (reports `0xffff`), and `wait4` encodes POSIX wait status for
  exits, signals, stops and continues. Ctrl-Z (`0x1a`) in console reads
  echoes `^Z`, queues `SIGTSTP` on the reading process and returns `-EINTR`.
  New embedded `/bin/jobtest` (`user/jobtest.c`, 5 checks: `SIGSTOP` stopped
  and `SIGCONT` resumed, `SIGTSTP`/`WCONTINUED` 0xffff, `SIGKILL` wakes a
  stopped child, `WNOHANG` then exit status 7, and a child ignoring `SIGTSTP`
  is not stopped). `qiming-userland`: `kill` accepts `CONT`, `STOP` and
  `TSTP` names; `cat` retries reads interrupted with `-EINTR`; `sh` gained
  job control — `&` starts a background command (printed as `[N] PID`), the
  `jobs`/`fg [%id]`/`bg [%id]` builtins, a table of up to 8 jobs (4 pids per
  job), `jobs` listing `Running`/`Stopped`/`Done`, `fg` resuming with
  `SIGCONT` and waiting in the foreground (reporting `[N] Stopped CMD` if
  stopped again), `bg` printing `[N] CMD &`, a foreground command stopped by
  Ctrl-Z becoming a job, and the shell ignoring `SIGINT`/`SIGTSTP` so Ctrl-C
  and Ctrl-Z affect only the foreground program.
- Kconfig-style configuration and tiny builds (M4 slice 3.0): new
  `Kconfig` declares five bool symbols (`USERLAND`, `DEMO_REPO`,
  `EMBEDDED_TESTS`, `DEV`, `QFS`, all default `y`) and
  `scripts/kconfig.py` implements `defconfig`, `oldconfig`, a
  line-oriented `menuconfig` and `syncconfig` (emitting `build/config.mk`
  and `build/autoconf.h`). New Makefile targets `defconfig`, `oldconfig`,
  `menuconfig` and `mrproper`; `build/config.mk` is included automatically
  and regenerated (clearing the staged initrd) when `.config`, `Kconfig`
  or the script changes. `CONFIG_USERLAND` gates the qiming-userland
  programs in the initrd, `CONFIG_DEMO_REPO` the `/repo` demo repository,
  `CONFIG_EMBEDDED_TESTS` the five ring-3 self-test programs, `CONFIG_DEV`
  the `/dev` nodes (`vfs_dev_init()`) and `CONFIG_QFS` the `/disk` mount
  (`qfs_init()`). Without a `.config` every symbol takes its default, so
  the default build is unchanged (27 initrd files, 161 checks). All
  symbols off gives a tiny build: 3 initrd files (`/sbin/init`,
  `/bin/hello`, `/etc/motd`), a 90 KB kernel and a boot straight to the
  kernel shell; `USERLAND`/`DEV`/`QFS` off keeps 10 initrd files. CI gained
  a Kconfig smoke step (drives `menuconfig`, checks the initrd size and
  boots the tiny image) and now runs `make defconfig && make clean && make`
  for the main build. New `docs/kconfig.md`.
- Bootable El Torito CD image (M4 slice 3.1): new `tools/mkiso.py` wraps
  the raw disk image in an ISO 9660 image with a single no-emulation boot
  entry (boot image = the full `qiming.img`, load segment `0x07C0`,
  `sector_count` = image sectors, load RBA 23). New `make iso` target (and a
  `make img` alias for `make image`). SeaBIOS loads the whole image at
  `0x7C00` without an INT 13h CD drive, so `boot/stage1.asm` now probes INT
  13h with a one-sector read of LBA 1 and checks the stage2 magic at
  `0x0700`; when unavailable it validates the "QDS2" magic at `0x7E00`,
  copies stage2 backwards (overlapping ranges) to `0xA000` and sets a
  "QBDC" memory-boot marker at `0x0700`. `boot/stage2.asm` starts with the
  "QDS2" magic (entry now `0xA000 + 4`), reads the kernel header/body from
  `0xFC00`/`0xFE00` in memory-boot mode and copies the body straight from
  `0xFE00` to `0x100000` in long mode; a raw disk boot is unchanged
  (161/160/159 checks still pass). CI gained an ISO boot smoke step
  (`make iso`, `-cdrom build/qiming.iso -boot d`, checks the ramfs mount and
  prompt); docs/boot-protocol.md documents the CD layout and memory-boot
  path.
- Minimal distro recipe (M4 slice 3.2): new `distro/minimal/` builds the
  kernel, a `qiming-userland` checkout, a `welcome` package (via
  `tools/mkpkg.py` into `/repo`) and a bootable El Torito ISO in one command
  (`bash distro/minimal/build.sh`, options `--userland PATH`, `--no-smoke`),
  then boots the ISO in QEMU and checks the ramfs mount and ring-3 prompt.
  Artifacts (`qiming-minimal.iso`, `qiming-minimal.img`,
  `qiming-minimal-data.img`, `manifest.txt`, `SHA256SUMS`, `smoke.log`) land
  in `distro/minimal/out/`. The recipe uses its own Kconfig-style
  `config` (`USERLAND=y`, `DEV=y`, `QFS=y`, `DEMO_REPO=n`,
  `EMBEDDED_TESTS=n`), an `overlay/` tree (`/etc/motd`, `/etc/os-release`)
  and an out-of-tree `BUILD` directory. The Makefile gained
  `INITRD_OVERLAY`/`OVERLAY_FILES`: `tools/mkinitrd.py` takes an optional
  overlay directory and merges it at pack time (overlay files replace root
  files). The distro initrd has 23 files; `qpm install welcome` works inside
  the booted distro. `kernel/userprog.asm` now receives the initrd and fault
  demo paths through `-DINITRD_PATH`/`-DFAULT_PATH` so a custom `BUILD=...`
  embeds its own files. CI gains a distro recipe step; the README and
  `distro/minimal/README.md` document the recipe and how to fork it
  (161/160/159 main-suite checks unchanged).
- Release engineering (M4 slice 3.3): new `tools/mkrelease.sh` (and `make
  release`) builds a complete release set in one command: an out-of-tree
  default-config kernel build plus userland, versioned
  `qiming-os-<ver>.iso`/`.img`/`-data.img`/`-initrd.img`/`-kernel.bin`,
  reproducible source tarballs for both repositories (`git archive`, or a
  zero-timestamp sorted tar outside git), `qiming-userland-<ver>-bin.tar.gz`,
  release notes extracted from `CHANGELOG.md`, an ISO boot smoke test,
  `SHA256SUMS` and an optional gpg signature `SHA256SUMS.asc` when `SIGN_KEY`
  is set (`--no-build`/`--no-smoke` reuse the previous build). New
  `.github/workflows/release.yml` runs on `v*` tags: builds the release set,
  verifies the checksums and publishes a GitHub Release with `gh`. New
  `docs/release.md` documents the tooling, artifacts, verification, signing
  and release steps. The first tag (`v0.1.0`) is still pending; the tag
  workflow is untested until then.
- Loadable kernel modules (M4 slice 3.4): new `include/qiming/module.h` and
  `kernel/module.c` implement a runtime loader for ELF64 relocatable objects
  (ET_REL, EM_X86_64) from the ramfs. The loader copies the `SHF_ALLOC`
  sections into an aligned heap image (module file up to 256 KiB, image up to
  512 KiB, 64 sections, `MODULE_MAX = 8` modules), resolves undefined symbols
  against a small exported table (`kprintf`, `kmalloc`, `kfree`, `memset`,
  `memcpy`, `strcmp`, `shell_register_command`, `shell_unregister_command`,
  `sched_sleep_ms`) and applies `SHT_RELA` relocations
  (`R_X86_64_NONE/64/PC32/PLT32/32/32S`; unresolved symbols and unknown
  relocation types are reported and the module rejected). A module must
  define `int qiming_module_init(void)` and may define
  `void qiming_module_exit(void)`; a failing init is unloaded again. The
  shell gained a dynamic command table
  (`shell_register_command`/`shell_unregister_command`, listed by `help`)
  and the `insmod PATH`, `rmmod NAME` and `lsmod` commands. The example
  module `/lib/modules/hello.ko` (`kernel/modules/hello.c`) registers the
  `hello [ARG]` command and prints `[hello.ko] init`/`[hello.ko] exit`. The
  initrd now carries 28 files (11 without userland, 4 with every Kconfig
  symbol off); the suite passes 171/170/169 checks at 2048M/1536M/1024M, the
  ISO smoke test expects 28 files and the minimal distro 24 files.
- PCI enumeration and IPv4 networking (M5 slice 5.0): new `kernel/pci.c`/
  `pci.h` (CF8/CFC configuration-space access, `pci_find`, `pci_list`, and the
  `lspci` shell command) and `kernel/net.c`/`net.h` — a polled e1000 driver
  (BAR0 mapped at `PCI_MMIO_BASE = 0xE0000000` with `PTE_PCD`/`PTE_PWT`, MAC
  read from the EEPROM/RAH registers, 8-entry RX and TX descriptor rings),
  ARP (8-entry cache), IPv4/ICMP echo, and a DHCP client
  (DISCOVER/OFFER/REQUEST/ACK, options 1/3/6/53/54) with the `net`,
  `dhcp` and `ping IP [COUNT]` shell commands. `outl`/`inl` were added to
  `io.h` and `PTE_PWT`/`PTE_PCD` to `paging.h`. QEMU's default e1000 NIC
  works with user-mode networking (`10.0.2.15`, `255.255.255.0`,
  `10.0.2.2`, `10.0.2.3`). The initrd is unchanged at 28 files (11 without
  userland, 4 tiny); the suite passes 178/177/176 checks at
  2048M/1536M/1024M.
- Socket layer and HTTP client (M5 slice 5.1): new `kernel/sock.c`/`sock.h`
  add an `AF_INET` socket layer (`socket`, `bind`, `connect`, `sendto`,
  `recvfrom` = syscalls 34..38, plus the matching errno values, `struct
  qk_sockaddr_in`, `QK_AF_INET`, `QK_SOCK_STREAM`/`QK_SOCK_DGRAM`,
  `DT_SOCK` and `S_IFSOCK` in the UAPI). Up to 16 sockets live in a table;
  descriptors carry a `sock` pointer with a reference count (retained across
  `dup2` and `fork`), `read`/`write` route to sockets, `fstat` reports
  `S_IFSOCK`, `lseek` returns `-ESPIPE`, and sockets are released when the
  last descriptor closes; `proc_fd_alloc_sock` allocates a descriptor.
  **UDP**: `bind` (port 0 picks a free port from 49152, conflicts return
  `-EADDRINUSE`), `connect`/`sendto` (datagrams up to 1472 bytes through
  `net_udp_send`), blocking `recvfrom` with a 4-entry receive queue (source
  address returned, truncated datagrams keep their tail), `connect` +
  `send`/`recv` via `write`/`read`. **TCP client**: a minimal state machine
  (`CLOSED`, `SYN_SENT`, `ESTABLISHED`, `CLOSE_WAIT`, `ERROR`) with a
  3-way handshake (`connect` retries the SYN four times, 500 ms apart,
  returns `-ETIMEDOUT`; an RST yields `-ECONNREFUSED`), stop-and-wait
  sending (MSS 1400, four 500 ms retries), in-order receive accumulation
  (8 KiB buffer) acknowledged with ACKs, FIN ending the stream (`read`
  returns 0) and RST reported as `-ECONNRESET`; there is no `listen`/
  `accept` yet. `kernel/net.c` gains `sock_udp_input`/`sock_tcp_input`
  dispatch (IPv4 protocol 6/17), `ip_checksum_pseudo`, the exported
  `net_ready`/`net_my_ip`/`net_poll`/`net_arp_resolve`/`net_arp_lookup`/
  `net_udp_send`/`net_tcp_send`, `network_pump` now uses a local frame
  buffer, and `PCI_MMIO_BASE` moved to the shared high-half window
  `0xFFFFFF8200000000` (`kernel/layout.h`) so user page tables (which copy
  the kernel's high-half entries) can reach the NIC from syscalls. The
  embedded `/bin/socktest` (`user/socktest.c`, 12 checks: socket creation,
  invalid domain/type, `bind`/`EADDRINUSE`, UDP echo round trip, HTTP over
  `write`/`read`, HTTP over `sendto`/`recvfrom`, FIN EOF, and a closed port
  returning `-ECONNREFUSED`) runs against host HTTP and UDP-echo servers
  reached through QEMU slirp at `10.0.2.2`. `qiming-userland` gains
  `programs/wget.c` (HTTP/1.0 GET, `http://IP[:PORT]/PATH [OUT]`, saves the
  body or prints it, exits 1 on non-200/errors) and the
  `qk_socket`/`qk_bind`/`qk_connect`/`qk_sendto`/`qk_recvfrom` wrappers with
  `qk_htons`/`qk_htonl` and socket `qk_strerror` strings. The initrd now
  has 30 files (12 without userland, 4 tiny); the minimal distro 25; the
  suite passes 182/181/180 checks at 2048M/1536M/1024M. The e1000 TX
  descriptor-reuse bug and the user-CR3 MMIO fault are fixed (see Fixed).
- Host-name resolution and `wget` host names (M5 slice 5.2): `kernel/dns.c`
  resolves names through `/etc/hosts` (packed in the initrd with `127.0.0.1
  localhost`, `10.0.2.2 host` and `10.0.2.3 dns`), dotted-quad IPv4 literals,
  and DNS A-record queries sent over UDP port 53 to the DHCP DNS server
  (`10.0.2.3` under QEMU slirp; three attempts 700 ms apart, response parsing
  with name compression and CNAME-safe answer walking). New syscall 39
  `gethostbyname(name, addr)` returns a network-order IPv4 address (`-ENOENT`
  when not found, `-ETIMEDOUT`, `-ENETUNREACH`/`-EHOSTUNREACH` without a
  configured network, `-EINVAL` for a bad name); `kernel/net.c` gains
  `net_dns_server()`, `net_next_hop()` (on-link versus gateway routing used by
  the UDP/TCP senders and `ping`), `dns_udp_input()` delivery and the `dns
  HOSTNAME` shell command (also listed by `help`); `qiming-userland` adds the
  `qk_gethostbyname` wrapper, the matching ABI declarations and lets `wget`
  accept `http://HOST[:PORT]/PATH`. The initrd now holds 31 files (13 without
  the userland checkout, 5 with every Kconfig symbol off) and the minimal
  distro recipe 26 files; the test suite reports 187/186/185 checks at
  2048M/1536M/1024M (the DNS checks cover `dns 10.0.2.2`, the `/etc/hosts`
  name `host`, a real `example.com` A lookup through the slirp DNS server,
  and `wget http://host:PORT/hello.txt` saved to `/dlhost.txt`).
- TCP server sockets (M5 slice 5.3): `kernel/sock.c` gains a passive-open
  path: `listen(fd, backlog)` (syscall 40; `SOCK_STREAM` only, auto-binds
  when unbound, backlog clamped to 1..8, state `LISTEN`) and `accept(fd,
  addr, addrlen)` (syscall 41; blocks up to 15 s yielding and polling the
  NIC, writes the peer `struct qk_sockaddr_in`, installs each incoming
  connection into a new file descriptor).  A SYN for a listening socket
  allocates a child connection (`parent`, `accepted_pending`), replies with
  `SYN|ACK` and hands it over on accept; closing a listener drops
  unaccepted children and detaches accepted ones; reads on a listener
  return `-ENOTCONN`.  `kernel/sock.h` exports `sock_sys_listen`/
  `sock_sys_accept`, `kernel/syscall.c` dispatches 40/41, and both UAPI
  copies declare the two calls.  `qiming-userland` adds `qk_listen`/
  `qk_accept` and a new `tcpserv PORT` program (one-connection TCP echo
  server: binds, listens, accepts, echoes until EOF and prints `tcpserv:
  listening on port N`, `tcpserv: connection from A.B.C.D:P`, `tcpserv:
  connection closed (N bytes echoed)`).  `scripts/test.py` starts QEMU with
  an explicit `-netdev user,hostfwd=tcp:127.0.0.1:PORT-:18080` and e1000
  device, runs `tcpserv 18080`, connects from the host through the port
  forward, sends `ping over tcp` and checks the echo, the summary and the
  exit status (3 new checks).  The initrd now holds 32 files (13 without
  userland, 5 with every Kconfig symbol off) and the minimal distro recipe
  27 files; the test suite reports 190/189/188 checks at 2048M/1536M/1024M.
- Multi-user permissions (M5 slice 5.4): each VFS node now carries a 12-bit
  mode and an owner (`uid`/`gid`), stored in the QFS1 entry table (the 16
  reserved bytes hold `u16 mode, uid, gid, pad` plus 8 reserved bytes;
  entries written by older images read as 0644/0:0).  The kernel starts
  processes with root credentials (0:0); `fork`/`execve` inherit them and
  set-user-ID (04000) / set-group-ID (02000) program bits apply on `execve`
  (`/bin/su` is 04755 root).  Access checks apply the owner/group/other bits
  (root bypass) in `open`/`openat` (read needs `r`, write needs `w`, creating
  or truncating needs write on the parent, new files take the caller as
  owner), `execve` (needs `x`), `chdir` (search), `getdents64` (read),
  `mkdir`, `unlink` and `rename` (write+search on the parent); directories
  default to 0755, files to 0644, `/dev` nodes to 0666, and initrd `/bin`
  and `/sbin` files to 0755.  New syscalls 42 `getuid`, 43 `getgid`,
  44 `setuid`, 45 `setgid`, 46 `chmod`, 47 `chown` (root may switch uid/gid
  freely, others only keep their own ids; `chmod` is owner or root; `chown`
  is root only and `-1` keeps a field); `struct qk_stat` gains `st_uid` and
  `st_gid` and `stat`/`fstat` report the node's mode and owner.  The initrd
  adds `/etc/passwd` (`root` 0:0 and `user` 1000:1000) and the embedded
  `/bin/permtest` (five permission checks, `permtest: 5 passed, 0 failed`);
  the userland gains `id`, `chmod`, `chown`, the setuid-root `su`
  (`su [USER] [CMD...]`, `su --print-ids`) and `ls -l` prints mode, uid, gid
  and size; the initrd now holds 38 files (15 without userland, 6 with every
  Kconfig symbol off) and the minimal distro recipe 32 files; the test suite
  reports 196/195/194 checks at 2048M/1536M/1024M.
- USB UHCI host controller, device enumeration and HID keyboard (M5 slice
  5.5): `kernel/usb.c`/`usb.h` drive the Intel PIIX3 UHCI controller
  (`8086:7020`, I/O BAR at PCI config offset 0x20), disable the legacy
  keyboard/mouse SMM emulation, allocate a 4 KiB frame list and DMA pages
  from the PMM and run a control queue head chained to a periodic interrupt
  queue head. Control transfers use SETUP, DATA0/DATA1 and STATUS transfer
  descriptors with retries; `usb_enumerate` reads the first 8 bytes of the
  device descriptor, assigns an address, reads the full device and
  configuration descriptors and string descriptors, and supports hubs
  (class 9): downstream ports are powered, queried with class GET_STATUS,
  reset and enumerated recursively (depth 2, up to 8 ports per hub; the
  QEMU hub-descriptor request falls back to 8 ports). Addresses 1..127,
  up to 8 devices. The first HID boot keyboard (interface `03/01/01`) gets
  an interrupt IN transfer descriptor; `usb_poll` runs from the PIT tick,
  translates the 8-byte boot report with the US key map (including shift)
  and feeds new key presses into the shared input ring via `input_push`.
  `usb_init` runs after interrupts are enabled and before `/sbin/init`;
  boot prints `[ ok ] usb: UHCI at 00:01.2` with the port and device counts
  and a `[ ok ] usb: <loc> addr N vvvv:pppp NAME [cc/ss/pp]` line per
  device; the new shell command `lsusb` lists the devices.
  `scripts/test.py` starts QEMU with `-usb -device usb-kbd -device
  usb-mouse` (QEMU places the mouse behind its automatic root hub), checks
  the UHCI summary, the keyboard/hub/mouse lines and `lsusb` (`0627:0001`,
  `QEMU USB Keyboard`, `QEMU USB Mouse`, `[03/01/01]`, `[03/01/02]`), three
  new checks; the suite reports 199/198/197 checks at 2048M/1536M/1024M.
  The initrd is unchanged (38 files, 15 without userland, 6 tiny; minimal
  distro 32 files).
- Bluetooth host stack and virtual HCI controller (M5 slice 5.6): new
  `kernel/bt.c`/`bt.h` implement a Bluetooth host stack over a transport
  interface (`bt_register_transport` with send and pump callbacks,
  `bt_rx_hci` for inbound events and ACL data): HCI command/event handling
  (reset, read local version, read buffer size, set event mask, write scan
  enable; command/event flow control), L2CAP (fixed signalling channel
  0x0001 with connection request/response, configuration and
  disconnection; dynamic channels 0x0040+; up to 6 channels, 1024-byte PDU,
  segmentation and re-assembly, `bt_l2_send`), an SDP client and server
  (service search and attribute request encoding/parsing) and RFCOMM
  (SABM/UA/DM, multiplexer DLCI 0 and DLCI 2 for channel 1, MSC, UIH data
  frames, `bt_rfcomm_write`); `bt_init` registers a virtual HCI controller
  with a simulated peer (BD_ADDR `02:51:49:00:00:01`, Serial Port service
  0x1101 at record handle 0x00010000 named `QimingOS RFCOMM`, RFCOMM
  echo), `bt_poll` drains the receive path; `usb.c` detects USB Bluetooth
  primary controllers (class `E0/01/01`), records the interrupt-IN and
  bulk IN/OUT endpoints and registers the "USB HCI" transport
  (`usb_bt_send`/`usb_bt_pump`); boot prints `[ ok ] bt: virtual HCI
  controller, BD_ADDR 02:51:49:00:00:01, HCI 0x0c, LMP 0x0c, manufacturer
  0x0051` and the shell commands `bt`, `btsdp` and `btrfcomm` report the
  stack, run an SDP service search and echo `hello-bt` over an RFCOMM
  channel; `scripts/test.py` checks the boot line and the three commands
  (four new checks); the suite reports 203/202/201 checks at
  2048M/1536M/1024M (the initrd is unchanged: 38 files, 15 without
  userland, 6 tiny; minimal distro 32 files).
- RTL8139 NIC driver and a third QEMU session (M5 slice 5.7): `kernel/net.c`
  now supports the Realtek RTL8139 (`10ec:8139`) alongside the Intel e1000.
  The NIC backend is selected at boot by `net_init()`, which tries
  `e1000_init()` and then `rtl8139_init()`; `nic_rx_frame()`/`nic_tx_frame()`
  dispatch to `e1000_*` or `rtl_*` through `g_nic_kind`, and `net_status()`
  prints the active driver name. The RTL8139 driver is polled: it finds the
  device on PCI, enables I/O decoding and bus mastering, reads its I/O BAR
  (BAR0), takes the MAC address from the station-address registers, allocates
  an 8 KiB RX ring (three physical frames) and four 2 KiB TX buffers,
  programs RBSTART/CAPR/IMR/ISR/RCR/TCR and enables RX/TX; RX reads packet
  headers from the ring (4-byte status/length header, 4-byte CRC, 4-byte
  alignment) and advances CAPR (which is 16 bytes behind the read pointer),
  while TX hands a descriptor to the NIC by clearing its OWN bit (bit 13) in
  TxStatus and waits for OWN to come back, matching the RTL8139 register
  semantics rather than the e1000 DD bit. `net.h` documents both NICs.
  `scripts/test.py` runs a third QEMU session with `-netdev
  user,id=net0 -device rtl8139,netdev=net0,mac=52:54:00:12:34:56` and checks
  the boot line `[ ok ] net: rtl8139 at 00:03.0, mac 52:54:00:12:34:56, link
  up`, the DHCP lease, `net` status and `ping 10.0.2.2` (four new checks);
  the suite reports 207/206/205 checks at 2048M/1536M/1024M (the initrd is
  unchanged: 38 files, 15 without userland, 6 tiny; minimal distro 32 files).
- AHCI SATA controller and a fourth QEMU session (M5 slice 5.8): new
  `kernel/ahci.c`/`ahci.h` implement a polled AHCI driver found through a new
  `pci_find_class(base, subclass, progif)` helper in `pci.c` (`01/06/01`).
  The driver enables memory space and bus mastering, maps the 4 KiB ABAR at
  `AHCI_MMIO_BASE` (a shared high-half window directly after the 32 KiB
  network MMIO area in `layout.h`), sets `GHC.AE`, walks the implemented
  ports (`CAP.NP`, `PI`), powers up each port with a present device, allocates
  one page for the command list/FIS/command table and registers disks as
  `ahci0`, `ahci1`, ... after an IDENTIFY DEVICE (`0xEC`) for the model string
  and the 48-bit LBA sector count. Reads and writes use `READ DMA EXT`
  (`0x25`) / `WRITE DMA EXT` (`0x35`) plus `FLUSH CACHE EXT` (`0xEA`) through
  command slot 0 with one PRDT entry and a shared 4 KiB DMA buffer (up to 8
  sectors per command, chunked for larger transfers), with interrupts masked
  while each polled command runs. `blk_init()` probes ATA and then AHCI;
  `qfs_init()` mounts a QFS1 disk on `ahci0` the same way as `ata1`
  (`qfs: mounted ahci0 at /disk`). `scripts/test.py` adds a fourth QEMU
  session with `-device ich9-ahci,id=ahci -device
  ide-hd,drive=ahcidisk,bus=ahci.0` over a copy of the populated QFS1 disk and
  checks the `ahci0`/block-layer boot lines, the QFS1 mount, `lsblk`,
  `blkread ahci0 0` (QFS1 magic), a file persisted from the earlier sessions
  and a write/read-back round trip (six new checks); the suite reports
  213/212/211 checks at 2048M/1536M/1024M (the initrd is unchanged: 38 files,
  15 without userland, 6 tiny; minimal distro 32 files).
- USB mass storage and a fifth QEMU session (M5 slice 5.9): new
  `kernel/usbmsd.c` implements the Bulk-Only Transport (CBW/CSW) with the
  SCSI transparent command set over the UHCI bulk endpoints (`TEST UNIT
  READY`, `INQUIRY`, `READ CAPACITY (10)`, `READ (10)`, `WRITE (10)`,
  `SYNCHRONIZE CACHE (10)`), one 512-byte sector per command. `usb_bulk_transfer`
  in `usb.c` moves up to 512 bytes as a chain of max-packet TDs on the shared
  control queue head, polls the transfer descriptors without relying on timer
  interrupts (so it also works while interrupts are masked around a QFS table
  update) and retries NAKs; `usb_enumerate` attaches interfaces with class
  `08/06/50` and registers the disk as `usb0` with the INQUIRY product string.
  Because USB devices are enumerated after the block layer's QFS scan,
  `usb_msd_attach` mounts the new disk at `/disk` when no QFS1 volume is
  mounted yet (`qfs: mounted usb0 at /disk`). `scripts/test.py` adds a fifth
  QEMU session with `-drive if=none,id=usbdisk,format=raw,file=... -device
  usb-storage,drive=usbdisk` over a copy of the populated QFS1 disk and checks
  the USB/MSD boot lines, the QFS1 mount, `lsblk`, `blkread usb0 0` (QFS1
  magic), a persisted file and a write/read-back round trip (six new checks);
  the suite reports 219/218/217 checks at 2048M/1536M/1024M (the initrd is
  unchanged: 38 files, 15 without userland, 6 tiny; minimal distro 32 files).
- Intel e1000e (82574L) NIC support and a sixth QEMU session (M5 slice
  5.10): `e1000_init()` in `kernel/net.c` now probes both `8086:100e`
  (82540EM, `e1000`) and `8086:10d3` (82574L, `e1000e`). The e1000e shares
  the legacy RX/TX descriptor rings and register layout used by the e1000
  driver (BAR0 mapped at `PCI_MMIO_BASE`, `RCTL`/`TCTL`/`TIPG`), but takes
  its MAC address from `RAL`/`RAH` rather than the EEPROM; `net_init` reports
  the detected device as `e1000` or `e1000e` and `nic_rx_frame`/`nic_tx_frame`
  dispatch unchanged. The suite reports 223/222/221 checks at
  2048M/1536M/1024M (the initrd is unchanged: 38 files, 15 without userland,
  6 tiny; minimal distro 32 files). `scripts/test.py` adds a sixth QEMU
  session with `-netdev user,id=net0 -device
  e1000e,netdev=net0,mac=52:54:00:12:34:56` and checks the e1000e boot line,
  the DHCP lease, `net` status and `ping 10.0.2.2` (four new checks).
- NVMe (NVM Express) controller driver and a seventh QEMU session (M5
  slice 6.0): new `kernel/nvme.c`/`nvme.h` finds an NVMe controller with
  `pci_find_class(0x01, 0x08, 0x02)`, maps its 64-bit BAR0 at
  `NVME_MMIO_BASE` (16 KiB in the shared high-half window after the AHCI
  ABAR), resets and enables the controller (`CC.EN`, 64-byte submission /
  16-byte completion entries), programs the 8-entry admin queues (`AQA`,
  `ASQ`, `ACQ`), runs `Identify` controller/namespace 1 (serial, model,
  `NSZE` and the LBA format, which must be 512-byte sectors) and creates the
  8-entry I/O completion and submission queues. I/O commands (NVM Read
  `0x02`, Write `0x01`, Flush `0x00`) move one 512-byte sector per command
  through a page-aligned PRP1 buffer, wait for the completion entry's phase
  tag and ring the CQ/SQ doorbells; writes end with an NVM Flush. Namespace
  1 is registered as block device `nvme0` (`blk_init` probes ATA, AHCI and
  then NVMe) so QFS1 mounts it at `/disk`. The suite reports 229/228/227
  checks at 2048M/1536M/1024M (the initrd is unchanged: 38 files, 15 without
  userland, 6 tiny; minimal distro 32 files). `scripts/test.py` adds a
  seventh QEMU session with `-drive if=none,id=nvmedisk,... -device
  nvme,id=nvme0,serial=QIMING0 -device nvme-ns,drive=nvmedisk,bus=nvme0`
  over a copy of the QFS1 disk and checks the controller/namespace boot
  lines, the QFS1 mount on `nvme0`, `lsblk`, `blkread nvme0 0`, a persisted
  file and a write/read-back round trip (six new checks).
- Compressed embedded initrd (M5 slice 6.1): `tools/mkinitrd.py` now
  compresses the QIR1 archive as a raw LZ4 block wrapped in a 12-byte
  `QILZ` header (`u32 unpacked_len`, `u32 compressed_len`) and falls back
  to plain `QIR1` when compression does not help; the packer round-trips
  its own output before writing and prints the packed/original sizes.
  `kernel/vfs.c` gains `lz4_block_decode()` (bounds-checked token,
  literal and match decoding with overlapping match copies) and folds
  the old parse loop into `initrd_parse()`; `vfs_init()` detects
  `QILZ`, unpacks into a `kmalloc()` buffer (4 MiB cap), parses the QIR1
  archive and frees the buffer. The default kernel image drops from
  508044 to 200844 bytes (`build/initrd.img` 370049 -> 59846 bytes),
  well under the bootloader's 512 KiB bounce-buffer limit and leaving
  headroom for more drivers; the tiny config drops from 155788 to
  143500 bytes (initrd 15426 -> 4105 bytes) and the ISO shrinks from
  585728 to 282624 bytes. Boot output and ramfs contents are unchanged;
  the suite still reports 229/228/227 checks.
- Virtio-net NIC driver and an eighth QEMU session (M5 slice 6.2): new
  polled legacy virtio-pci driver in `kernel/net.c` (`virtio_net_init` finds
  `1af4:1000`, enables I/O and bus mastering, resets the device, negotiates
  `VIRTIO_NET_F_MAC`, selects queue 0 (RX) and queue 1 (TX), reads the
  256-entry queue sizes, allocates 4 KiB-aligned descriptor/available/used
  rings and eight 2048-byte RX and TX buffers each, and sets
  ACK|DRIVER|DRIVER_OK). Each RX descriptor carries the 10-byte legacy
  `virtio_net_hdr` followed by the frame; `virtio_rx_frame` pops used entries
  and replenishes the available ring, `virtio_tx_frame` posts a single
  descriptor (virtio header + frame), kicks queue 1 and waits for the used
  ring index. The MAC comes from device config offset 0x14; `nic_rx_frame`/
  `nic_tx_frame` dispatch on `NIC_VIRTIO_NET`; `net_init` tries e1000/e1000e,
  RTL8139 and virtio-net. `scripts/test.py` adds an eighth QEMU session with
  `-netdev user,id=net0 -device virtio-net-pci,netdev=net0,mac=52:54:00:12:34:56`
  that checks the boot log (`[ ok ] net: virtio-net at 00:03.0, mac
  52:54:00:12:34:56, link up`), DHCP, `net` status and `ping 10.0.2.2`
  (four new checks; the suite reports 233/232/231 checks at
  2048M/1536M/1024M, initrd unchanged at 38/15/6 files and minimal distro
  32 files).
- ACPI power management and reboot through the ACPI reset register (M5
  slice 6.3): new `kernel/acpi.c` and `kernel/acpi.h` discover the RSDP
  (EBDA at the `0x40E` segment or the `0xE0000`-`0xFFFFF` BIOS area, checksum
  verified), walk the RSDT or the 64-bit XSDT to locate the FADT, read the
  DSDT and scan its AML for the `_S5_` package's two sleep types (integer
  encodings Zero/One/Ones/Byte/Word/DWord/QWord), and expose the PM1a/PM1b
  control ports and the FADT GAS reset register (I/O space). `acpi_init()`
  runs after the Bluetooth stack and logs the table addresses, `S5 SLP_TYP
  0x0/0x0`, `PM1a_CNT 0x0604` and the reset port (QEMU's PIIX4 FADT leaves
  the reset register zero, so the 8042 pulse remains the fallback). New
  shell commands: `acpi` dumps the tables, `poweroff` writes
  `SLP_TYP<<10 | SLP_EN` to PM1a_CNT (and PM1b_CNT when present), and
  `reboot` uses the ACPI reset register when firmware provides one before
  falling back to the 8042 reset line. `scripts/test.py` adds a ninth QEMU
  session for `acpi` and `poweroff` (QEMU exits 0) and a tenth for `reboot`
  (QEMU exits 0 under `-no-reboot`) - four new checks; the suite reports
  237/236/235 checks at 2048M/1536M/1024M (initrd unchanged at 38/15/6
  files, minimal distro 32 files).
- Legacy virtio-blk block driver (M5 slice 6.4): new `kernel/virtioblk.c`
  finds the legacy virtio-pci block device (`1af4:1001`), enables I/O and bus
  mastering and drives queue 0 through the legacy I/O BAR (device features
  0x00, guest features 0x04, queue PFN 0x08, queue size 0x0C, queue select
  0x0E, notify 0x10, status 0x12 and the capacity from config 0x14). One
  512-byte sector is moved per request through a three-descriptor chain
  (16-byte `virtio_blk_req { type, reserved, sector }`, the data buffer and
  a one-byte status field) for `VIRTIO_BLK_T_IN` (0), `VIRTIO_BLK_T_OUT` (1)
  and `VIRTIO_BLK_T_FLUSH` (4); `vblk_request` polls the used ring, checks
  the status byte and copies the data, and writes end with a flush. The disk
  is registered as block device `vblk0` (512-byte sectors) so QFS1 mounts it
  at `/disk` like the ATA, AHCI, USB and NVMe disks. `scripts/test.py` adds
  an eleventh QEMU session with `-drive if=none,id=vblkdisk,format=raw,file=...
  -device virtio-blk-pci,drive=vblkdisk` that checks the boot log (`[ ok ]
  virtio-blk: controller 1af4:1001 at 00:04.0, capacity 1024 sectors`, `[ ok ]
  virtio-blk: vblk0 (1024 sectors)`), the QFS1 mount on `vblk0`, `lsblk`,
  `blkread`, a persistent file and a write/read-back round trip (six new
  checks; the suite reports 243/242/241 checks at 2048M/1536M/1024M, initrd
  unchanged at 38/15/6 files and minimal distro 32 files).
- Read-only FAT32 filesystem driver (M5 slice 6.5): new `kernel/fat.c` and
  `kernel/fat.h` parse the FAT32 BPB (512-byte sectors, power-of-two sectors
  per cluster, two FATs, root cluster and volume label), walk FAT cluster
  chains and 8.3 directory entries (case-insensitive, skipping `.`/`..`, long
  file name entries and volume labels), resolve sub-directories and stream
  file contents. New shell commands `fatls DEV [PATH]` (list a volume root or
  sub-directory) and `fatcat DEV PATH` (print a file, up to 64 KiB) expose it
  on any 512-byte block device. `scripts/test.py` adds a twelfth QEMU session
  with a generated 66597-sector FAT32 volume on `ata1` (root entries
  `HELLO.TXT` and `DOCS`, a `DOCS/NOTE.TXT` nested file and the label
  `QIMINGFAT`) that checks the block device, `fatls`, `fatcat` and a
  missing-file error (six new checks); the suite reports 249/248/247 checks at
  2048M/1536M/1024M (initrd unchanged at 38/15/6 files, minimal distro 32
  files).
- Test suite: `scripts/test.py` now boots QEMU twice (second session checks the
  `#PF` diagnostic), tests `dmesg`, shell `sleep`, high physmap, the extended
  selftest, nine boot-time checks for `/sbin/init` (started as pid 1,
  `fork`, `execve` of `/bin/hello`, `wait4` statuses 10752, 0 and 0 for the
  pipe child, the pipe demo output, exit 0), two `runuser` round trips through
  ring 3 (children reaped with `wait4`; pids shifted to 5/6/7/8 and 9/10/11/12
  because init now forks three children), the ramfs (`ls /`, `cat /etc/motd`),
  the block layer (`lsblk`, `blkread ata0 64 1`), the fault-isolation demo
  (`runfault` -> status 139, shell alive), the QFS data disk (`ls /disk`,
  `run /bin/sh -c` writes/reads/`ls`/`rm`/`mkdir` under `/disk`, and
  persistence across a reboot — the second QEMU session reads back the files
  written in the first), the signal/small-syscall
  checks (`run /bin/sigtest`: kernel `[signal]` lines for SIGTERM/SIGUSR1 and
  the 6 program checks), the heap/mapping checks (`run /bin/heaptest`: 11
  program checks plus the `[fault]` line for the child that reads an unmapped
  page) and — when the userland is packed — the `run`/`sh`
  scenarios described above plus pipe/redirection scenarios (`echo | cat`,
  `echo > file` + `cat`, `>>` append and `<` input redirection, a three-stage
  pipeline, last-stage exit status), the `kill` utility reporting `ESRCH` and
  the coreutils (`cp`, `touch`, `head`, `wc`, `grep`, `sleep`: copy/read back,
  empty file visible in `ls`, `sh` writing a three-line file with
  redirections, `head -n 2`, `wc -l`, matching and non-matching `grep` exit
  statuses, and a `sleep 1` that takes about a second) and the package
  manager (`qpm list` empty, `qpm install hello` from `/repo`, `/usr/bin/qhello`
  running from the ramfs, `sh -c "cat /usr/share/qhello.txt"`, `qpm list`
  showing `hello 1.0.0`, `qpm install nosuch` failing with status 1, and
  `qpm remove hello` removing `/usr/bin/qhello`) and the device nodes
  (`run /bin/devtest` reporting 11 passed checks, `ls /dev`, `head -c 16
  /dev/zero | wc -c`, and `echo hi > /dev/null; cat /dev/null`) and the
  signal handlers (`run /bin/sighandler` reporting 4 passed checks and
  `run /bin/sighandler -c` receiving a real Ctrl-C byte on the serial
  console) and the rename/uname utilities (`run /bin/uname -a`, `mv` on
  ramfs and on `/disk`, `mv` replacing an existing file, `tail -n 1` from
  `sh` and on `/etc/motd`, and `/disk/kept.txt` surviving a reboot) and the job-control slice
  (`run /bin/jobtest` reporting 5 passed checks, `sh` background commands
  reported as `Done`/`Running` by `jobs`, and an interactive `sh` where
  Ctrl-Z stops `cat` (`[1] Stopped cat`), `jobs` lists it, `fg %1` resumes
  it, Ctrl-C kills it (`sh: killed by signal 2`) and the shell exits 0)
  and the loadable-module scenarios (`ls /lib/modules` listing `hello.ko`,
  `insmod /lib/modules/hello.ko` running the module init and printing
  `[module] loaded hello (`, `lsmod`, the module's `hello`/`hello again`
  command counting its calls and receiving its argument, a duplicate
  `insmod` rejected as already loaded, `rmmod hello` running the exit and
  unloading it, `hello` then reported as an unknown command, a missing
  module path failing, and `help` listing `insmod`/`rmmod`/`lsmod`) and
  the network scenarios (`lspci` listing `8086:100e`/`Ethernet controller` and
  the i440fx bridge, `net` showing the e1000 MAC at `00:03.0` and
  unconfigured IPv4, `dhcp` obtaining `10.0.2.15`/`255.255.255.0`/
  `10.0.2.2`/`10.0.2.3`, `net` confirming it, and `ping 10.0.2.2` and
  `ping 10.0.2.2 2` receiving every echo reply) and the socket scenarios
  (`run /bin/socktest UDP_PORT TCP_PORT CLOSED_PORT` reporting `12 passed, 0
  failed` against host HTTP and UDP-echo servers reached through slirp, and
  `run /bin/wget http://10.0.2.2:PORT/hello.txt /dl.txt` printing `HTTP/1.0
  200 OK` and `saved 21 bytes`, followed by `cat /dl.txt` returning `hello
  from the socket`), and the host-name scenarios (`dns 10.0.2.2` returning
  `dns: 10.0.2.2 -> 10.0.2.2`, `dns host` resolving from `/etc/hosts` to
  `10.0.2.2`, `dns example.com` resolving an A record through the slirp
  DNS server, and `wget http://host:PORT/hello.txt` saved to `/dlhost.txt`
  and read back with `cat /dlhost.txt`), and `tcpserv 18080` accepts a host
  connection through a QEMU host port forward (`hostfwd=...-:18080`), echoes
  `ping over tcp` back to the host and exits 0; multi-user permissions are
  checked with `run /bin/permtest` (`permtest: 5 passed, 0 failed`),
  `run /bin/id` (`uid=0(root) gid=0(root)`), `sh -c "echo x > /uf.txt;
  chmod 600 /uf.txt; chown 1000:1000 /uf.txt; ls -l /uf.txt"`
  (`-rw------- 1000 1000        3  /uf.txt`), `run /bin/su user /bin/id`
  (`uid=1000(user) gid=1000(user)`), `su user /bin/chmod 600 /etc/motd`
  (`operation not permitted`, exit 1) and `su user /bin/cat /etc/passwd`
  (exit 0); USB is checked at boot (`[ ok ] usb: UHCI at 00:01.2` with
  `2 port(s), 3 device(s)`, `QEMU USB Keyboard`, `QEMU USB Hub` and
  `QEMU USB Mouse`) and with `lsusb` (`0627:0001`, `QEMU USB Keyboard`,
  `QEMU USB Mouse`, `[03/01/01]`, `[03/01/02]`); Bluetooth is checked at
  boot (`[ ok ] bt: virtual HCI controller, BD_ADDR
  02:51:49:00:00:01, HCI 0x0c, LMP 0x0c, manufacturer 0x0051`) and through
  the shell commands `bt` (`bt: transport virtual HCI, state up`,
  `bt: bd_addr 02:51:49:00:00:01`, `bt: l2cap: 6 channel(s)`), `btsdp`
  (`bt: sdp: service 0x00010000 "QimingOS RFCOMM"`, `bt: sdp: ok (1
  service(s) found)`) and `btrfcomm` (`bt: rfcomm: DLCI 2 (channel 1) up`,
  `bt: rfcomm: echoed "hello-bt" (8 bytes)`); a third QEMU session with
  `-device rtl8139` checks the RTL8139 boot line, DHCP, `net` status and
  `ping 10.0.2.2`; a fourth QEMU session with `-device ich9-ahci` checks
  the `ahci0` boot lines, the QFS1 mount on `ahci0`, `lsblk`, `blkread`,
  a persistent file and a write/read-back round trip; a fifth QEMU session
  with `-device usb-storage` checks the `usb0` boot lines, the QFS1 mount on
  `usb0`, `lsblk`, `blkread`, a persistent file and a write/read-back round
  trip; a sixth QEMU session with `-device e1000e` checks the `e1000e` boot
  line, DHCP, `net` status and `ping`; a seventh QEMU session with `-device
  nvme -device nvme-ns` checks the controller/namespace boot lines, the QFS1
  mount on `nvme0`, `lsblk`, `blkread`, a persisted file and a write/read-back
  round trip; an eighth QEMU session with `-device virtio-net-pci` checks the
  `virtio-net` boot line, DHCP, `net` status and `ping`; a ninth QEMU session
  checks the ACPI boot lines, the `acpi` command and `poweroff` (QEMU exits
  0), a tenth checks `reboot` (QEMU exits 0 under `-no-reboot`), and an
  eleventh QEMU session with `-device virtio-blk-pci` checks the `vblk0`
  boot lines, the QFS1 mount on `vblk0`, `lsblk`, `blkread`, a persisted file
  and a write/read-back round trip; a twelfth QEMU session with a generated
  FAT32 volume on `ata1` checks `fatls` on the root and a sub-directory,
  `fatcat` on a root and a nested file, and a missing-file error; defaults to
  `-m 2048M` (249 checks; `QEMU_MEM=1536M` gives 248, `QEMU_MEM=1024M` gives
  247), and CI runs the 2048M and 1536M matrices.
- Initrd contents: `/sbin/init`, `/bin/hello`, `/bin/sigtest`, `/bin/heaptest`,
  `/bin/devtest`, `/bin/sighandler`, `/bin/jobtest`, `/bin/socktest`,
  `/bin/permtest`, `/etc/hosts`, `/etc/motd`, `/etc/passwd`,
  `/lib/modules/hello.ko` (the example loadable module) plus
  `/bin/sh`, `/bin/echo`, `/bin/cat`, `/bin/ls`, `/bin/rm`, `/bin/mkdir`,
  `/bin/kill`, `/bin/cp`, `/bin/touch`, `/bin/head`, `/bin/tail`, `/bin/wc`,
  `/bin/grep`, `/bin/sleep`, `/bin/qpm`, `/bin/mv`, `/bin/uname`,
  `/bin/wget`, `/bin/tcpserv`, `/bin/id`, `/bin/chmod`, `/bin/chown` and
  `/bin/su` when `qiming-userland` is present, plus the
  demo repository `/repo/index.json` and `/repo/pool/hello/hello-1.0.0-x86_64.qpk` (38
  files; the boot log reports `ramfs mounted at / (38 files, ...)`, or 15
  without the userland checkout, or 6 with every Kconfig symbol off).
- Tooling: `tools/mkimage.py` disk image builder, `tools/mkinitrd.py` ramfs
  image builder, `tools/mkfs.py` QFS1 data disk image builder,
  `tools/mkpkg.py` `.qpk`/repository builder (the `/repo` demo),
  `scripts/test.py` headless QEMU test suite,
  `scripts/screenshot.sh` headless VGA capture, `scripts/ppm2png.py`,
  `tools/setup-server.sh`, `tools/add-spdx.sh`, `kernel/userprog.asm` embeds
  the user ELFs and the initrd.
- Open-source governance files: `LICENSE` (GPL-2.0), `CONTRIBUTING.md`, `DCO`,
  `GOVERNANCE.md`, `MAINTAINERS`, `CODE_OF_CONDUCT.md`, issue/PR templates, CI.
- Documentation: architecture, boot protocol, syscall ABI draft, package format
  draft, open-source/distribution model, roadmap, testing guide.

### Fixed

- The e1000 driver reused TX descriptors incorrectly: `nic_tx_frame()` waited
  for a used descriptor's DD bit and then returned `-1` when it was set, so
  after the 8-entry ring filled once every subsequent frame (SYN, ACK, data)
  silently failed to send and TCP connections timed out. The ring now tracks
  `tx_used[]`, waits only for a previously used slot, and reuses it; the
  socket tests and `wget` then pass. Relatedly, the NIC MMIO window is now
  mapped in the shared high-half page tables (`PCI_MMIO_BASE =
  0xFFFFFF8200000000` in `kernel/layout.h`, `paging_map()` accepts
  supervisor high-half addresses), because the old low-half mapping existed
  only in the kernel PML4 and user processes faulted on the first e1000
  register access from a socket syscall.
- `kernel/userprog.asm` hardcoded `incbin "build/initrd.img"` and
  `"build/user/fault.elf"`, so a build with a custom `BUILD=...` directory
  (as used by `distro/minimal`) still embedded the default `build/` tree's
  files; the Makefile now passes the paths through `-DINITRD_PATH` and
  `-DFAULT_PATH`.
- `vfs_rename_from` stored a raw NUL byte inside the `'\0'` character literal
  (`t->name[0] = '<NUL>'`), which newer GCC builds flag with "null character(s)
  preserved in literal"; the source now uses the escaped `'\0'`.
- ATA PIO writes could fail transiently on a busy CI host, losing the first
  `write()` calls of an `echo` and leaving a phantom QFS table entry that
  reappeared after a reboot; `ata_rw` now delays, waits for the drive and
  retries with a soft reset, and `qfs.c` rolls back table entries when a
  write fails.
- stage1 jumped to `0xA000:0` (linear `0xA0000`, VGA memory) instead of
  `0x0A00:0` (linear `0xA000`); stage2 never executed.
- stage2 wrote disk-address-packet fields at offsets +4/+6/+8/+12/+16 instead
  of +2/+4/+6/+8/+12 — reading the kernel with INT 13h AH=42h failed with
  `AH=01`. Verified on the build server: `make test` -> 27 passed, 0 failed.
- PMM did not reserve the kernel's `.bss` (not present in the flat image loaded
  from disk), so the first 2 MiB heap allocation zeroed the PMM bitmap and boot
  stack and the kernel hung in `kheap_init`. The PMM now reserves everything
  up to the linker's `_kernel_end`.
- Scheduler kept exited threads as `dead` rows; the slot is now reaped
  immediately and reused by the next `sched_create()`.
- Kernel banner and `about` command still said "MIT License" despite the
  repository adopting GPL-2.0-only; both now print `GPL-2.0-only`.
- stage2 serial boot diagnostics (`S2`, `!AH/DL`) are now behind
  `%define DEBUG_SERIAL` (off by default) so the serial console is clean.
- `paging_physmap_extend()` only mapped whole 1 GiB chunks below the top of
  RAM, so with 1.5 GiB of guest RAM the 1–2 GiB chunk was left unmapped and
  the high-memory selftest page-faulted (`CR2=0xffffff80dffdf000`). It now
  rounds the top up to a 1 GiB boundary (`ngigs = (top + 1 GiB - 1) >> 30`).
- `scripts/test.py` matched the first `qiming> ` in the stream; after `dmesg`
  that was a prompt echoed inside the ring-buffer dump, shifting every later
  command's output by one. `command()` now waits for the prompt to be the last
  bytes received (`wait_prompt()`).
- CI runners moved to Ubuntu 26.04 (GCC 15+, QEMU 10.2): the default
  `x86-64-v3` code generation produced 256-bit AVX moves that the default
  `qemu64` CPU model does not support, so the kernel triple-faulted during
  early boot (`#GP` -> `#DF`, `IDT` not yet loaded; RIP `0xffffffff80100df0`).
  The kernel is now compiled with `-march=x86-64 -mno-avx -mno-avx2` pinned in
  the top-level `Makefile`, independent of the host GCC's default `-march`.
- `scripts/test.py` raced the serial console after `panic`/`fault`: it
  snapshotted as soon as `KERNEL PANIC` arrived, before the message and register
  dump were written (seen on a faster CI runner, failing "panic: diagnostic
  printed"). Both tests now wait for the final `The system has been halted`
  line before snapshotting.
- `dmesg` truncated its ring-buffer dump at 1023 characters because
  `cmd_dmesg` passed the 8 KiB log buffer through `kprintf("%s", ...)`'s
  1 KiB format buffer; it now writes the ring with `console_write()` into an
  8 KiB buffer. `console_log_read()` also returned the oldest bytes instead
  of the newest when the caller's buffer was smaller than the log.
- `selftest` "kheap failure paths" assumed a nearly empty heap and failed once
  the ramfs allocated its nodes; it now sizes the near-full allocation from
  `kheap_largest_free()`. The block self-test passed a 16-byte buffer to a
  512-byte sector read (`u8 hdr[16]`) — fixed to `BLK_SECTOR_SIZE`.
- `qfs_init()` read the 512-byte superblock into a 4-byte stack buffer
  (`u8 sb[4]`), smashing its own return address and triple-faulting the kernel
  right after the `qfs: mounted ...` line (QEMU `v=0e IP=0`); the buffer is now
  `QFS_BLOCK_SIZE` bytes.
- `fs_load()` allocated only `entry->size` bytes for file data but read whole
  512-byte sectors into it (`blk_read` transfers complete sectors), corrupting
  the next heap block header ("kheap corruption: bad magic") on the second
  boot; the data buffer is now `blocks * QFS_BLOCK_SIZE` bytes (the VFS keeps
  only the file's `size` bytes).
- `scripts/test.py`: two truncation checks compared against literal
  backslash-`r`-backslash-`n` instead of CRLF; the ramfs boot check now
  accepts 4, 5, 7, 8, 10, 11, 12, 18, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32 or 38 files
  so the boot checks run in every configuration.
- `scripts/test.py` required a particular interleaving of the two `demo`
  threads (`demo1 step 2` before `demo2 step 4`); under timer preemption
  one thread could reach its end before the other yielded, failing the
  check on CI. It now asserts that each thread started before the other
  finished.
- `user/sigtest.c`: an escaped `\"\/etc\"` literal produced a multi-character
  constant warning; the test string is now `"/etc"`.
- The 1.5 GiB CI job lost six bytes ("hello ") from the middle of a pasted
  command line: QEMU's stdio serial backend feeds a whole line into the 16-byte
  16550 FIFO at once, so while the shell was busy echoing a character the FIFO
  could overrun and drop bytes silently (receive was polled and the LSR
  overrun bit was never inspected). Receive is now interrupt driven: the UART
  raises the receive-data-available interrupt (IER `0x01`, 1-byte FIFO
  trigger), IRQ4 is unmasked, and `serial_irq_handler()` drains the FIFO into
  the 256-byte input ring; the polling path is kept for code that runs with
  interrupts disabled. The harness's input stress test (100 lines at 2 GiB and
  100 under single-threaded TCG with a CPU hog) showed no drops.
- The `qiming> ` prompt could be printed before `[boot] boot complete.
  Entering idle loop.` when the newly created shell thread was scheduled
  immediately (reproduced with single-threaded TCG). `sched_create("shell")`
  and the banner now run with interrupts disabled so the order is fixed.

### Notes

- No release yet. First release tag will be `v0.1.0` once the gates in
  `docs/open-source-model.md` are met; the release tooling (`make release`,
  `tools/mkrelease.sh`, `docs/release.md`) and the `v*` tag release workflow
  are in place (M4 slice 3.3).
