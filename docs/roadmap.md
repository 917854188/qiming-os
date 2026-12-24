# Roadmap

Each milestone ends with a tag or a documented demo, green tests, and updated
docs. The order reflects dependencies: user mode needs a stable memory manager,
a distribution needs userland and a filesystem.

## M0 — Boot on the build server (done, 2026-12-25)

- Transfer repo to the Linux build server; install toolchain with
  `tools/setup-server.sh`.
- Verify the two pending fixes (stage1 far jump selector, DAP field offsets).
- `make` builds `build/qiming.img`; `make test` (or `scripts/test.py`) passes.
- Add source file SPDX headers (`tools/add-spdx.sh`) and create the first
  signed git commits.
- Exit criteria: QEMU serial log shows the shell prompt, full self-test green,
  CI workflow runs on push.

## M1 — Kernel completeness (done, 2026-12-25)

Status (2026-12-25): log ring buffer, exception reporting with full register
dump and double-fault stack, timer sleep/wake, spinlocks, heap hardening,
high physmap above 1 GiB and the extended self-tests are implemented. The
headless suite passes 37/37 checks with `-m 2048M` and 36/36 with
`-m 1536M`; GitHub Actions CI is green on `d71facf` (run 51622463854) on
Ubuntu 26.04 / GCC 15+ / QEMU 10.2.1 after pinning the kernel to baseline
x86-64 (`-march=x86-64 -mno-avx -mno-avx2`) and fixing the panic-test serial
race. Scrollback/pager and priority scheduling are deferred to M5; the
round-robin scheduler already meets the exit criteria.

- Robust console (`\r\n` handling, scrollback), kernel ring buffer for logs.
- Exception reporting with faulting RIP/CS/CR2; double-fault stack.
- Timer-based sleep/sleep-wait in scheduler; priority or at least fairer
  round-robin; basic spinlocks/atomic primitives.
- Heap hardening (alignment, coalescing) and kmalloc failure paths.
- E820 handling for memory above 1 GiB: dynamic physmap (more than 1 GiB
  mapped when available) so servers with 2 GiB+ RAM can be used fully.
- Exit criteria: selftest extended to cover scheduler preemption, heap stress,
  paging map/unmap/check; QEMU run with `-m 2048` works.

## M2 — User mode and syscall ABI v1 (in progress)

Status (2026-12-25): slice 1 lands ring 3 with per-process page tables, a
SYSCALL entry trampoline, a static ELF64 loader and an embedded init program
(`runuser` in the shell); `write`, `exit`, `getpid`, `nanosleep` and
`sched_yield` work, and the headless suite covers the round trip twice (45
checks with `-m 2048M`, 44 with `-m 1536M`); CI is green on `46a0d36` (run
51626044167). Not yet: `fork`/`execve`/`wait4`, `/sbin/init` from a
filesystem, user-mode fault recovery, userland repo, pipes.

- GDT with TSS, ring 3 code/data segments, syscall/sysret (or int 0x80 first),
  per-process address space (higher-half kernel, user range split), process
  structure, fork/exec/exit/wait, ELF64 static loader.
- Syscalls from `docs/syscall-abi.md` v1: at minimum read/write/open/close/
  exit/fork/execve/wait4/getpid/brk/mmap/munmap/getcwd/nanosleep/sched_yield.
- `include/uapi/` headers installed; minimal userland: `init`, `sh`, `echo`,
  `cat`, `ls` (separate repository `qiming-userland`).
- Exit criteria: kernel boots, loads `/sbin/init` from image, shell prompt in
  ring 3, selftest + CI cover a fork/exec/pipe demo; ABI document marked v1
  and frozen.

## M3 — Filesystems, block layer, drivers

- VFS layer, ramfs (initrd), QFS (simple read-write) and/or FAT32 for
  interop; block layer + ATA PIO (AHCI later); `/dev` nodes as files (ttyS0,
  tty0, kbd0, mem, null).
- Better input: ANSI escape parsing, job control signals (SIGINT), basic
  line discipline; VGA framebuffer mode option.
- `qpm` package manager prototype implementing `docs/package-format.md`.
- Exit criteria: read/write files on disk across reboot; install a `.qpk` from
  local repo in QEMU; all tests green.

## M4 — Distribution readiness, v0.1.0

- Kconfig-style configuration (`make defconfig`, `make oldconfig`,
  `make menuconfig` scaffold), feature flags enabling tiny builds.
- Loadable kernel modules (`.ko`), relocated ELF modules, module symbols.
- `make iso` (El Torito) and `make img`; `distro/minimal/` example recipe
  building kernel + userland rootfs + packages in one command.
- Release engineering: `CHANGELOG.md`, signed `SHA256SUMS`, reproducible
  source tarball, CI release workflow, docs snapshot.
- Tag **v0.1.0** and publish; ABI v1 + boot protocol v1 declared stable.
- Exit criteria: a fresh Debian/Ubuntu box can `git clone` + `make iso` and
  boot the result in QEMU; a third-party `distro/minimal` fork recipe works.

## M5 — Beyond v0.1

- Networking: e1000/rtl8139 driver, ARP/IPv4/ICMP/UDP/TCP, sockets, minimal
  HTTP client; more QEMU devices.
- SMP, ACPI, APIC/IOAPIC timers, multi-user permissions, dynamic linker,
  POSIX threading (clone), signals expanded.
- Portability: factor `arch/x86_64` cleanly, explore riscv64/arm64; LTS
  branch `v0.1-stable` backports.
