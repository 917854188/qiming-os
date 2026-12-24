# QimingOS Architecture (as of v0.0, pre-release)

QimingOS is a small x86-64 operating system with its own kernel. This document
describes what exists today; planned work is marked *planned*.

## Boot chain

1. **stage1** (`boot/stage1.asm`, 512 bytes at LBA 0, loaded by the BIOS at
   `0x7C00`): sets up segments/stack, reads 40 sectors (LBA 1..40) to linear
   `0xA000` via INT 13h extensions (DAP), then far-jumps to `0x0A00:0x0000`.
2. **stage2** (`boot/stage2.asm`, linked `ORG 0xA000`): enables A20 via port
   `0x92`, collects an E820 map (max 64 entries at `0x8100`), loads the kernel
   boot header (LBA 64) and flat kernel body (LBA 65..) into a bounce buffer at
   `0x10000`, writes `boot_info` at `0x8000`, builds 4-level page tables, enters
   long mode, copies the kernel to physical `0x100000`, and jumps to
   `0xFFFFFFFF80100000`.
3. **kernel entry** (`kernel/entry.asm`): sets the kernel boot stack, zeroes
   `.bss`, passes the physical `boot_info` pointer through the physmap
   (`0xFFFFFFFFC0008000`) to `kernel_main`, which never returns.

See [boot-protocol.md](boot-protocol.md) for the exact contract.

## Virtual address space

| Range | Use |
|---|---|
| `0xFFFFFFFF80000000`–`0xFFFFFFFFBFFFFFFF` | kernel window, 2 MiB pages mapped to phys `0`–`1 GiB`; kernel linked at `0xFFFFFFFF80100000` (= phys `0x100000`) |
| `0xFFFFFFFFC0000000`–`0xFFFFFFFFFFFFFFFF` | low physmap, 2 MiB pages mapped to phys `0`–`1 GiB` |
| `0xFFFFFF8080000000`–`0xFFFFFF817FFFFFFF` | high physmap (PML4[511], PDPT[2..5]), up to 4 GiB of RAM mapped in 2 MiB pages at boot for physical memory above 1 GiB |
| low addresses `0`–`1 GiB` | identity map during boot only; removed by `paging_identity_drop()` once the kernel runs from the higher half |

Derived helpers live in `kernel/layout.h`: `phys_to_virt(pa)` uses the low
physmap for `pa < 1 GiB` and `PHYSMAP_HIGH_BASE + pa` for higher frames.
After the PMM has parsed E820, `paging_physmap_extend()` populates the high
window for every 1 GiB chunk up to the top of usable RAM (rounded up), so the
allocator can hand out frames above 1 GiB on machines with 2 GiB or more.
User mode uses one page table per process: the lower half maps the process's
ELF image (`0x400000`–`0x700000`) and its 16 KiB stack (`0x800000` down to
`0x7FC000`), while PML4 entries `256..511` are shared from the kernel PML4 so
the kernel remains mapped supervisor-only in the higher half. Kernel threads
run with the kernel PML4 (`sched` keeps the active CR3 per thread). `fork`
clones the user pages page by page into a new address space and copies the
parent's trap frame (`RAX = 0` in the child); `execve` builds a fresh address
space, loads the ELF, and lays out a fresh stack with `[argc][argv...][NULL]
[envp NULL]` and a 16-byte-aligned `RSP`. Page tables are freed when the
process is reaped or replaced by `execve`. Faults raised while executing in ring 3
(`#PF`, `#GP`, `#UD`, `#DE`, `#BP`, `#OF`) are mapped to POSIX signal numbers
by `user_fault_signal()` in `idt.c`: the kernel prints one diagnostic line,
kills only that process and records wait status `128 + signal` (the `runfault`
command ends with status 139 = SIGSEGV; the shell keeps running).

## Kernel subsystems

| Subsystem | Files | Notes |
|---|---|---|
| Console / serial / printf | `console.c`, `serial.c`, `printf.c` | COM1 (115200 8N1) + VGA text mode output; 8 KiB kernel log ring buffer (`dmesg`); `kprintf`/`panic` |
| CPU / GDT | `cpu.c` | GDT + flat segments + TSS with IST for double faults; ring 3 segments (`0x1B` data, `0x23` code) and per-CPU `cpu_kstack_top` for `TSS.rsp0` |
| Interrupts | `idt.c`, `interrupts.asm`, `pic.c` | IDT, exception handlers (full register/RIP/CR2 dump), IRQ dispatch, 8259 PIC remap |
| Timer | `pit.c` | PIT at ~100 Hz, tick counter |
| Input | `keyboard.c`, `input.c` | PS/2 keyboard scancode set 1 decoder, ring buffer, line editing |
| Physical memory | `pmm.c` | bitmap allocator over E820 usable RAM up to 4 GiB; reserves kernel/boot regions; below-limit and above-minimum allocation helpers |
| Virtual memory | `paging.c` | walks the boot page tables; dynamic high physmap extension; map/unmap/inspect, 4 KiB pages in the low arena |
| Heap | `kheap.c` | free-list allocator on top of PMM, magic/range/overflow checks, `kheap_validate()`, `kheap_largest_free()` |
| Scheduler | `sched.c` | round-robin preemption and timer sleep/wake (`sched_sleep_ms`); threads may be kernel threads or user processes (`sched_create_user`, `sched_clone_user`) and carry their own page table (`sched_set_user_cr3`); `MAX_THREADS = 16`; `spinlock.h` atomics; `threads`, `demo`, `sleep` commands |
| Processes / ELF | `proc.c`, `elf.c` | process table (16 named slots, parent pid), `proc_fork`, `proc_execve` (path + `argv` from user space), `proc_wait4`, `proc_spawn_path`/`proc_spawn_path_argv` (ELF from the ramfs, optional `argv`), `proc_spawn_init` (boot `/sbin/init` as pid 1), `proc_spawn_fault`, `proc_wait`, `proc_exit_current`, per-process page tables with `copy_from_user`/`copy_to_user`, per-process file descriptor table (16 fds, `struct qk_file` with node/pipe/console/flags/offset, `proc_fd_*`, `proc_fd_alloc_pipe`, `proc_dup2`; fd 0/1/2 start as console descriptors and may be redirected with `dup2`; pipe references are retained by `fork`/`dup2` and released by `close` and process exit) and current directory (`proc_cwd`/`proc_set_cwd`, inherited by `fork`), static ELF64 loader, embedded `/sbin/init` (`user/init.c`), `/bin/hello` (`user/hello.c`) and crash demo (`user/fault.c`), all embedded by `kernel/userprog.asm`; `init` now also runs a pipe demo: `fork` + `dup2` of the write end + `execve("/bin/echo")`, parent reads `hello via pipe` from the read end |
| Pipes | `pipe.c`, `pipe.h` | 16 kernel pipe objects, each a 4 KiB ring buffer with reader/writer counts; `pipe_create`, `pipe_retain_read/write`, `pipe_release_read/write`, `pipe_read_buf` (yields while empty and writers exist, returns 0 at EOF), `pipe_write_buf` (yields while full, returns `-EPIPE` when no readers remain); freed when both counts drop to zero |
| VFS / ramfs | `vfs.c`, `vfs.h`, `tools/mkinitrd.py` | VFS front-end + RAM filesystem mounted at `/` from an embedded initrd (`initrd_start`..`initrd_end`). Archive format **QIR1**: `"QIR1"`, `u32 version=1`, `u32 entry_count`, then entries of `u32 name_len`, `u32 data_len`, name (path without leading `/`), data; directories are implicit in names. Supports lookup (`vfs_lookup`, `vfs_lookup_from`), create file, read, write (offset/extend), directory enumeration (`vfs_dir_entry`, `vfs_readdir`); limits: 64 files, 64 KiB per file. `make` packs `build/initrd/root` into `build/initrd.img`; the embedded programs give `/sbin/init`, `/bin/hello`, `/etc/motd`, and a sibling checkout of `qiming-userland` (`USERLAND_DIR`, default `../qiming-userland`) adds `/bin/sh`, `/bin/echo`, `/bin/cat` and `/bin/ls` (7 files total) |
| Block layer | `blk.c`, `blk.h`, `ata.c` | device registry (`blk_register`/`blk_get`/`blk_find`/`blk_device_count`), `blk_read`/`blk_write` with sector bounds checks; 64 KiB `ram0` ramdisk (128 sectors) for tests, and a primary-master ATA PIO driver `ata0` (LBA28, 512-byte sectors, polling after each command) reading the boot image's LBA 64 `QMKB` header in selftest and `blkread` |
| Syscalls / user mode | `syscall.c`, `sysentry.asm` | `syscall`/`sysret` MSRs, entry trampoline saving the trap frame on the process kernel stack and returning with `iretq`; implemented: `read`, `write`, `open`, `close`, `stat`, `fstat`, `lseek`, `openat`, `getcwd`, `chdir`, `getdents64`, `exit`, `getpid`, `nanosleep`, `sched_yield`, `fork`, `execve`, `wait4`, `pipe`, `dup2`; `read`/`write` dispatch on the descriptor kind (console, file, pipe); others return `-ENOSYS` |
| Shell / self-test | `main.c`, `selftest.c` | serial command shell (`about`, `help`, `dmesg`, `ls`, `cat`, `lsblk`, `blkread`, `mem`, `e820`, `uptime`, `sleep`, `echo`, `threads`, `demo`, `selftest`, `run`, `runuser`, `runfault`, `fault`, `panic`); `run PATH [ARGS...]` starts an ELF from the ramfs with an `argv` and waits for it; the kernel starts `/sbin/init` as pid 1 and waits for it (`proc_wait`) before the shell starts; `selftest` runs 16 in-kernel checks at 2 GiB |
| Panic | `panic.c` | prints message (or full exception frame) and halts |

## Planned work (not in tree yet)

- The rest of the ABI table beyond the current subset: `mkdir`/`unlink`,
  `fchdir`/`waitpid`, `brk`/`mmap`/`munmap`, `kill`/signals,
  `gettimeofday`, `ioctl`; dynamic linking.
- Filesystems beyond the in-memory ramfs: a writable persistent FS (QFS/FAT32),
  AHCI, `/dev` nodes as files (ttyS0, kbd0, null, ...).
- More userland in `qiming-userland`: the shell running as pid 1 in ring 3
  instead of the kernel shell, utilities over the file syscalls (`mkdir`,
  `rm`, `cp`, `mv`), an editor and a package tool.
- Kernel modules, Kconfig-style configuration, SMP, networking.

## Build

`Makefile` builds `build/kernel.elf` / `kernel.bin` with freestanding C11 flags
(`-mcmodel=kernel -mno-red-zone -mno-sse -mno-80387`, no stack protector),
links at `0xFFFFFFFF80100000` (`kernel/linker.ld`), and `tools/mkimage.py`
assembles the disk image. It also builds the embedded ring-3 programs
(`build/user/init.elf`, `build/user/hello.elf`, `build/user/fault.elf`),
builds the sibling `qiming-userland` checkout when present (`$(USERLAND_DIR)`,
default `../qiming-userland`; `/bin/sh`, `/bin/echo`, `/bin/cat`, `/bin/ls`;
`sh` supports `;` sequences, pipelines `a | b | c` up to four stages and
`<`/`>`/`>>` redirections, plus quoting),
packs the ramfs image with `tools/mkinitrd.py` and embeds the ELFs and the
initrd in the kernel via `kernel/userprog.asm` (`initrd_start`/`initrd_end`).
`scripts/test.py` boots the image headless in QEMU and drives the serial shell.
