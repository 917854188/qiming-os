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
User mode (M2 slice 1) uses one page table per process: the lower half maps
the process's ELF image (`0x400000`–`0x700000`) and its 16 KiB stack
(`0x800000` down to `0x7FC000`), while PML4 entries `256..511` are shared from
the kernel PML4 so the kernel remains mapped supervisor-only in the higher
half. Kernel threads run with the kernel PML4 (`sched` keeps the active CR3
per thread). Page tables are freed when the process is reaped.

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
| Heap | `kheap.c` | free-list allocator on top of PMM, magic/range/overflow checks, `kheap_validate()` |
| Scheduler | `sched.c` | round-robin preemption and timer sleep/wake (`sched_sleep_ms`); threads may be kernel threads or user processes (`sched_create_user`) and carry their own page table; `spinlock.h` atomics; `threads`, `demo`, `sleep` commands |
| Processes / ELF | `proc.c`, `elf.c` | process table (4 slots), `proc_spawn_init`, `proc_wait`, `proc_exit_current`, per-process page tables with `copy_from_user`/`copy_to_user`, static ELF64 loader, embedded init program (`user/init.c`, `kernel/userprog.asm`) |
| Syscalls / user mode | `syscall.c`, `sysentry.asm` | `syscall`/`sysret` MSRs, entry trampoline saving the trap frame on the process kernel stack and returning with `iretq`; implemented: `write`, `exit`, `getpid`, `nanosleep`, `sched_yield`; others return `-ENOSYS` |
| Shell / self-test | `main.c`, `selftest.c` | serial command shell (`dmesg`, `fault`, `sleep`, `runuser`); `selftest` runs in-kernel checks (13 as of M1) |
| Panic | `panic.c` | prints message (or full exception frame) and halts |

## Planned work (not in tree yet)

- User-mode fault recovery (kill the offending process instead of panicking),
  `fork`/`execve`/`wait4` syscalls and the rest of the ABI table beyond the
  current subset; dynamic linking.
- Filesystems: VFS + ramfs + QFS/FAT32, block layer + ATA/AHCI driver.
- Kernel modules, Kconfig-style configuration, SMP, networking.

## Build

`Makefile` builds `build/kernel.elf` / `kernel.bin` with freestanding C11 flags
(`-mcmodel=kernel -mno-red-zone -mno-sse -mno-80387`, no stack protector),
links at `0xFFFFFFFF80100000` (`kernel/linker.ld`), and `tools/mkimage.py`
assembles the disk image. `scripts/test.py` boots the image headless in QEMU
and drives the serial shell.
