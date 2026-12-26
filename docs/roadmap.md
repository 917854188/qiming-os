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

Status (2026-12-25): user mode works end to end — ring 3 with per-process page
tables, a SYSCALL entry trampoline, a static ELF64 loader, an embedded init
program (`runuser`), and user-mode fault isolation (a ring-3 fault kills only
that process with a POSIX signal; `runfault` exits 139 = SIGSEGV; commit
`71df752`). Slice 1.3 adds a VFS with a ramfs mounted from an embedded initrd
(`/sbin/init`, `/bin/hello`, `/etc/motd`) and the first block layer (ramdisk
`ram0`, primary-master ATA PIO `ata0`) with `ls`, `cat`, `lsblk` and
`blkread`. Slice 1.2 adds `fork`/`execve`/`wait4`: the kernel now starts
`/sbin/init` as pid 1 and waits for it before the shell, and `init` forks a
child that exits 42 and a child that `execve`s `/bin/hello` with an argv.
Slice 1.4 adds the file syscalls over the ramfs (`read`, `write`, `open`,
`close`, `stat`, `fstat`, `lseek`, `openat`, `getcwd`, `chdir`, `getdents64`),
per-process descriptor tables and current directories, a `run PATH [ARGS...]`
shell command, and the separate
[qiming-userland](https://github.com/917854188/qiming-userland) repository
(`sh`, `echo`, `cat`, `ls` on a tiny freestanding C library) whose programs
are packed into the initrd as `/bin/*`. Slice 1.5 adds pipes and redirection:
`pipe` and `dup2` syscalls with 16 kernel 4 KiB pipe buffers, `read`/`write`
on pipe descriptors (non-blocking when data is ready, yielding while empty or
full, `-EPIPE` without readers, EOF when all write ends close), pipe end
reference counting across `fork`/`dup2`/`close`/exit, a boot pipe demo in
`/sbin/init` (`fork` + `dup2` + `execve("/bin/echo")` read back by the
parent), and `qiming-userland`'s `sh` now supports `|` pipelines (up to four
stages) and `<`/`>`/`>>` redirections. Slice 1.6 starts M3: a **QFS1**
persistent filesystem on the second IDE disk (`build/data.img`, mounted at
`/disk` at boot; writes survive a reboot), new `mkdir`/`unlink` syscalls, the
`mkfs`/`mount` shell commands, `tools/mkfs.py`, VFS QFS-backed file nodes, and
userland `rm`/`mkdir`. Slice 1.7 adds signal delivery: `kill(pid, sig)` with a
per-process pending-signal mask, default termination (`wait4` status = signal,
`[signal] pid N (name): killed by signal S`), `SIGCHLD` posted to parents and
ignored, delivery on syscall return and on the timer tick; plus `gettimeofday`
(PIT), `fchdir` and `waitpid`, the embedded `/bin/sigtest` (`user/sigtest.c`)
and the userland `kill` utility (initrd is 11 files: `/sbin/init`,
`/bin/hello`, `/bin/sigtest`, `/etc/motd`,
`/bin/{sh,echo,cat,ls,rm,mkdir,kill}`). Slice 1.8 adds the process heap and
anonymous mappings: `brk` (heap from the end of the loaded image up to
`0x7FC000`, zero-filled pages, shrink returns frames), `mmap`/`munmap`
(anonymous private mappings, 32 VMAs, first-fit or `MAP_FIXED` in the
`0x10000000..0x20000000` window, 256 MiB per mapping, copy-on-fork, unmapped
by `execve`), six-argument syscalls (`R8`/`R9`), the embedded
`/bin/heaptest` (`user/heaptest.c`, 11 checks including a child that faults
on an unmapped page) and the userland `qk_brk`/`qk_mmap`/`qk_munmap` and
`qk_syscall6` wrappers (initrd is 12 files: `/sbin/init`, `/bin/hello`,
`/bin/sigtest`, `/bin/heaptest`, `/etc/motd`,
`/bin/{sh,echo,cat,ls,rm,mkdir,kill}`). Slice 1.9 widens the userland
with six more utilities built on the existing syscalls — `cp` (copy files),
`touch` (create files), `head -n` (first lines), `wc [-lwc]` (line/word/byte
counts, multi-file totals), `grep [-vn]` (substring line matching, exit 0/1/2)
and `sleep` (nanoseconds); the initrd now carries 18 files with the userland
(`/bin/{sh,echo,cat,ls,rm,mkdir,kill,cp,touch,head,wc,grep,sleep}` plus the
five embedded entries) and the suite passes 128/128 checks at 2 GiB, 127/127
at 1536M and 126/126 at 1024M. Slice 2.0 is the first `qpm` package-manager
prototype: `tools/mkpkg.py` builds a demo repository under `/repo` in the
initrd (`index.json` plus `pool/hello/hello-1.0.0-x86_64.qpk`, a ustar archive
with `meta.json` first and a payload), and the userland `qpm` utility
(`list`/`info`/`install`/`remove`) verifies the index SHA-256, the ustar
headers and the payload SHA-256, installs the payload under the ramfs root
and records packages in `/var/lib/qpm/`; the initrd now carries 21 files with
the userland and the suite passes 135/135 checks at 2 GiB, 134/134 at 1536M
and 133/133 at 1024M. Slice 2.1 adds `/dev` character-device nodes
(`/dev/null`, `/dev/zero`, `/dev/console`, `/dev/tty`, `/dev/tty0`,
`/dev/ttyS0`, `/dev/kbd0`, `/dev/mem`; `VFS_TYPE_DEV`, `DT_CHR`, `-EPERM`
unlink, `-ESPIPE` lseek), the `ioctl` syscall (`TIOCGWINSZ` -> 80x25,
`-ENOTTY` elsewhere), `head -c`, the `qk_ioctl()` wrapper and the embedded
`/bin/devtest` (11 checks); the initrd then carried 22 files with the
userland and the suite passed 140/140 checks at 2 GiB, 139/139 at 1536M and
138/138 at 1024M. Slice 2.2 adds signal handlers: `sigaction` (30) and
`sigreturn` (31), per-process `sig_handlers[32]` and `sig_frame`, a user-stack
`sigframe` plus syscall trampoline so a handler can return and resume the
interrupted context (`read` returns `-EINTR`), handler inheritance across
`fork` and reset on `execve`, Ctrl-C (`0x03`) in console reads queuing
`SIGINT` and returning `-EINTR`, the shell discarding the interrupted line and
reprompting, `sh` ignoring `SIGINT` and reprompting, and the embedded
`/bin/sighandler` (4 handler checks plus a `-c` Ctrl-C mode); the initrd now
carries 23 files with the userland and the suite passes 142/142 checks at
2 GiB, 141/141 at 1536M and 140/140 at 1024M. Slice 2.3 adds the `rename`
(32) and `uname` (33) syscalls (`vfs_rename_from`, `qfs_file_rename`,
`struct qk_utsname`, `-EXDEV`), the `mv`, `uname` and `tail` utilities (17
userland programs), hardened ATA PIO writes (delays, BSY waits, `FLUSH`
retries, soft-reset retry) and QFS table rollback on write failure; the
initrd then carried 26 files with the userland and the suite passed 152/152
checks at 2 GiB, 151/151 at 1536M and 150/150 at 1024M. Slice 2.4 adds job
control: `SIGCONT`/`SIGSTOP`/`SIGTSTP` (stop parks the process until
`SIGCONT`/`SIGKILL`; `SIGSTOP` is uncatchable), `wait4` options
`QK_WNOHANG`/`QK_WUNTRACED`/`QK_WCONTINUED` with POSIX wait status (exit,
signal, stop `(sig<<8)|0x7f`, continue `0xffff`), Ctrl-Z queuing `SIGTSTP`,
the embedded `/bin/jobtest` (5 checks), `sh` background commands `&` and
the `jobs`/`fg`/`bg` builtins, `kill` names `CONT`/`STOP`/`TSTP` and `cat`
retrying `-EINTR`; the initrd now carries 27 files with the userland and
the suite passes 161/161 checks at 2 GiB, 160/160 at 1536M and 159/159 at
1024M. The M4 slices below keep the suite green and end at 28 initrd files
and 171/170/169 checks at 2 GiB/1536M/1024M. Not yet: nested signals, `SA_RESTART`, process groups and sessions,
and the kernel shell being replaced by `/bin/sh` running as pid 1 in ring
3.

- GDT with TSS, ring 3 code/data segments, syscall/sysret (or int 0x80 first),
  per-process address space (higher-half kernel, user range split), process
  structure, fork/exec/exit/wait, ELF64 static loader.
- Syscalls from `docs/syscall-abi.md` v1: at minimum read/write/open/close/
  exit/fork/execve/wait4/getpid/brk/mmap/munmap/getcwd/nanosleep/sched_yield.
- `include/uapi/` headers installed; minimal userland: `init`, `sh`, `echo`,
  `cat`, `ls` (separate repository `qiming-userland`, done: commit `3320f51`).
- Exit criteria: kernel boots, loads `/sbin/init` from image, shell prompt in
  ring 3, selftest + CI cover a fork/exec/pipe demo; ABI document marked v1
  and frozen. (Still open: the ring-3 login shell.)

## M3 — Filesystems, block layer, drivers

- Extend the M2 ramfs/VFS and block layer (ramdisk `ram0`, ATA PIO `ata0`):
  QFS (simple read-write; **done, slice 1.6**: `build/data.img` on `ata1`,
  `/disk`, persistence across reboot, `mkdir`/`unlink`, `rm`/`mkdir`) and/or
  FAT32 for persistence, AHCI, mount points beyond `/disk`; `/dev` nodes as
  files (**done, slice 2.1**: `/dev/null`, `/dev/zero`, `/dev/console`,
  `/dev/tty`, `/dev/tty0`, `/dev/ttyS0`, `/dev/kbd0`, `/dev/mem` with
  `ioctl(TIOCGWINSZ)`; `/dev/mem` access is a stub returning `-EPERM`).
- Better input: ANSI escape parsing, job control (process groups, stopping
  jobs), basic line discipline; VGA framebuffer mode option. (Basic `kill`
  delivery from slice 1.7, `sigaction` handlers and Ctrl-C `SIGINT` from the
  console are done in slice 2.2; job control, stopping signals and `sh`
  `jobs`/`fg`/`bg`/`&` are done in slice 2.4; ANSI escapes, process groups
  and sessions, and signal nesting are still open.)
- `qpm` package manager prototype implementing `docs/package-format.md`
  (**done, slice 2.0**: `tools/mkpkg.py`, demo repository `/repo` in the
  initrd, `qpm list|info|install|remove` with SHA-256 and ustar validation,
  `/var/lib/qpm` records; local uncompressed repositories only).
- Exit criteria: read/write files on disk across reboot (QFS: done); install a
  `.qpk` from local repo in QEMU (done, slice 2.0); all tests green.

## M4 — Distribution readiness, v0.1.0

- Kconfig-style configuration (`make defconfig`, `make oldconfig`,
  `make menuconfig` scaffold), feature flags enabling tiny builds
  (**done, slice 3.0**: `Kconfig` with `USERLAND`/`DEMO_REPO`/
  `EMBEDDED_TESTS`/`DEV`/`QFS`, `scripts/kconfig.py`, `docs/kconfig.md`,
  a tiny build with a 4-file initrd and ~98 KB kernel, CI smoke step).
- Loadable kernel modules (`.ko`), relocated ELF modules, module symbols
  (**done, slice 3.4**: `include/qiming/module.h` + `kernel/module.c` ELF64
  `ET_REL` loader with `SHT_SYMTAB`/`SHT_RELA` relocations and an exported
  symbol table, dynamic shell commands, `insmod`/`rmmod`/`lsmod`, the example
  `/lib/modules/hello.ko` registering `hello [ARG]`, initrd 28 files
  (11 without userland, 4 tiny), suite 171/170/169 checks, CI tiny/ISO/distro
  smokes expecting 4/28/24 files; remainder: module dependencies/parameters).
- `make iso` (El Torito) (**done, slice 3.1**: `tools/mkiso.py` wraps
  `qiming.img` as a no-emulation boot image; stage1 falls back to the
  BIOS-loaded CD image when INT 13h is unavailable and stage2 reads the
  kernel from `0xFC00`/`0xFE00`; `make img` alias; CI ISO boot smoke step).
  `distro/minimal/` example recipe building kernel + userland rootfs +
  packages in one command (**done, slice 3.2**: `distro/minimal/build.sh`
  builds the kernel (own Kconfig-style config), a `qiming-userland`
  checkout, a `welcome` `.qpk` package and `qiming-minimal.iso` out-of-tree
  in `distro/minimal/out/`, writes `manifest.txt`/`SHA256SUMS`, smoke-boots
  the ISO (24-file ramfs) and is run in CI; `INITRD_OVERLAY` +
  `tools/mkinitrd.py` overlay merging, `-DINITRD_PATH`/`-DFAULT_PATH` in
  `kernel/userprog.asm`).
- Release engineering: `CHANGELOG.md`, signed `SHA256SUMS`, reproducible
  source tarball, CI release workflow, docs snapshot (**done, slice 3.3**:
  `tools/mkrelease.sh` / `make release` builds the versioned images, both
  source tarballs, the userland binary tarball, release notes, `SHA256SUMS`
  and an optional gpg `SHA256SUMS.asc` (`SIGN_KEY`); `.github/workflows/
  release.yml` runs on `v*` tags, verifies checksums and publishes a GitHub
  Release; `docs/release.md` documents it. The first tag is still pending).
- Tag **v0.1.0** and publish; ABI v1 + boot protocol v1 declared stable.
- Exit criteria: a fresh Debian/Ubuntu box can `git clone` + `make iso` and
  boot the result in QEMU; a third-party `distro/minimal` fork recipe works.

## M5 — Beyond v0.1 (in progress)

Status (2026-12-26): slice 5.0 adds PCI configuration access
(`kernel/pci.c`, `lspci`), a polled e1000 driver (`kernel/net.c`), ARP,
IPv4/ICMP echo and a DHCP client, with the `net`, `dhcp` and `ping IP
[COUNT]` shell commands; QEMU's default e1000 NIC works with user-mode
networking. Slice 5.1 adds the AF_INET socket layer (`kernel/sock.c`:
`SOCK_DGRAM` UDP and a client-only `SOCK_STREAM` TCP, syscalls 34..38),
`/bin/socktest` and the userland `wget` HTTP/1.0 client. Slice 5.2 adds
host-name resolution (`kernel/dns.c`: `/etc/hosts` and UDP DNS A queries to
the DHCP DNS server, `gethostbyname` syscall 39, the `dns HOSTNAME` shell
command and host-name URLs in `wget`). Slice 5.3 adds TCP server sockets
(`listen`/`accept` in `kernel/sock.c`, syscalls 40/41, the userland
`tcpserv` echo server and a QEMU host-port-forward test). Slice 5.4 adds
multi-user permissions (`uid`/`gid` and 12-bit file modes in the VFS and the
QFS1 entry table, owner/group/other access checks, set-user-ID/set-group-ID
program bits, syscalls 42..47 `getuid`/`getgid`/`setuid`/`setgid`/`chmod`/
`chown`, `/etc/passwd`, `/bin/permtest`, and the userland `id`, `chmod`,
`chown` and setuid-root `su`). Slice 5.5 adds a USB UHCI host controller
driver (`kernel/usb.c`: PIIX3 `8086:7020`, control and interrupt transfers,
device addresses, hub support and a HID boot keyboard, `usb_poll` on the
PIT tick, the `lsusb` shell command and QEMU `-usb -device usb-kbd -device
usb-mouse` tests). Slice 5.6 adds a Bluetooth host stack (`kernel/bt.c`:
HCI, L2CAP, SDP client/server and RFCOMM, a virtual HCI controller with a
simulated SDP/RFCOMM peer, USB HCI transport hooks in `usb.c`, and the
`bt`/`btsdp`/`btrfcomm` shell commands). Slice 5.7 adds a polled RTL8139 NIC
driver (`10ec:8139`, I/O BAR, 8 KiB RX ring and four TX buffers in
`kernel/net.c`) selected at boot when no e1000 is present, with a third QEMU
session using `-device rtl8139`. Slice 5.8 adds a polled AHCI SATA driver
(`kernel/ahci.c`, `pci_find_class`, block devices `ahci0`..`ahci5`) and a
fourth QEMU session with `-device ich9-ahci` and `ide-hd` over the QFS1
disk. Slice 5.9 adds a USB mass-storage driver (`kernel/usbmsd.c`: Bulk-Only
Transport with SCSI commands over the UHCI bulk endpoints, block device
`usb0`) and a fifth QEMU session with `-device usb-storage` over the QFS1
disk. Slice 5.10 adds the Intel 82574L (`e1000e`) NIC alongside the e1000
driver and a sixth QEMU session with `-device e1000e`. Slice 6.0 adds an
NVMe controller driver (`kernel/nvme.c`, block device `nvme0`, admin and
I/O queues, NVM Read/Write/Flush) and a seventh QEMU session with `-device
nvme -device nvme-ns`. Slice 6.1 compresses the embedded initrd with an
LZ4 block (`QILZ`, decoded by `vfs_init()`), cutting the default kernel
image from 508044 to 200844 bytes and leaving headroom inside the
bootloader's 512 KiB bounce limit. Slice 6.2 adds a legacy virtio-pci
virtio-net driver (`kernel/net.c`, queue 0 RX / queue 1 TX, 10-byte
`virtio_net_hdr`, `VIRTIO_NET_F_MAC`) and an eighth QEMU session with
`-device virtio-net-pci`. Slice 6.3 adds ACPI power management
(`kernel/acpi.c`: RSDP/RSDT/FADT/DSDT discovery, DSDT `_S5_` sleep type,
PM1a_CNT writes for `poweroff`, FADT reset register for `reboot`) and
ninth/tenth QEMU sessions. Slice 6.4 adds a legacy virtio-blk driver
(`kernel/virtioblk.c`: queue 0, three-descriptor request chains for IN/OUT/
FLUSH, block device `vblk0`) and an eleventh QEMU session with `-device
virtio-blk-pci`. Slice 6.5 adds a read-only FAT32 filesystem driver
(`kernel/fat.c`: BPB validation, FAT cluster chains, case-insensitive 8.3
names, sub-directories), the `fatls` and `fatcat` shell commands, and a
twelfth QEMU session with a generated FAT32 volume. The suite passes
249/248/247 checks at
2048M/1536M/1024M (initrd 38 files, 15 without userland, 6 tiny; minimal
distro 32 files).

- Networking: e1000 driver, ARP/IPv4/ICMP/DHCP (**done, slice 5.0**);
  RTL8139 NIC driver and a third QEMU session (**done, slice 5.7**);
  e1000e (82574L) NIC driver and a sixth QEMU session (**done, slice 5.10**);
  virtio-net (legacy virtio-pci) NIC driver and an eighth QEMU session
  (**done, slice 6.2**);
  UDP/TCP sockets and the minimal HTTP client (**done, slice 5.1**;
  remaining: other QEMU devices, interrupt-driven RX).
- AHCI SATA controller: `pci_find_class`, polled AHCI driver
  (`kernel/ahci.c`), `IDENTIFY`, `READ/WRITE DMA EXT`, `FLUSH CACHE
  EXT`, block devices `ahci0`..`ahci5`, QFS1 on a SATA disk and a fourth
  QEMU session (**done, slice 5.8**).
- NVMe controller: `kernel/nvme.c`, admin queue + `Identify`, 8-entry I/O
  queues, NVM Read/Write/Flush, block device `nvme0`, QFS1 on an NVMe disk
  and a seventh QEMU session (**done, slice 6.0**).
- Virtio-blk: legacy virtio-pci block driver (`kernel/virtioblk.c`, PCI
  `1af4:1001`, queue 0, 16-byte request + 512-byte data + status descriptor
  chain, READ/WRITE/FLUSH, block device `vblk0`), QFS1 on the virtio disk
  and an eleventh QEMU session (**done, slice 6.4**).
- Read-only FAT32 filesystem: `kernel/fat.c`/`fat.h` (BPB validation, FAT
  cluster chains, case-insensitive 8.3 names, sub-directories, 64 KiB
  `fatcat` buffer), `fatls`/`fatcat` shell commands and a twelfth QEMU
  session with a generated FAT32 volume (**done, slice 6.5**; remaining:
  write support, long file names, multiple mount points).
- Compressed embedded initrd: `tools/mkinitrd.py` LZ4-compresses the QIR1
  archive behind a `QILZ` header; `vfs_init()` unpacks it with
  `lz4_block_decode()` (default kernel 508044 -> 200844 bytes, initrd
  370049 -> 59846 bytes, tiny kernel 143500 bytes) (**done, slice 6.1**).
- TCP server sockets: `listen`/`accept`, the `tcpserv` echo server and a
  QEMU host port forward test (**done, slice 5.3**).
- Host name resolution: `/etc/hosts`, UDP DNS A queries via the DHCP DNS
  server, `gethostbyname` (39) and `wget http://HOST/...` (**done, slice
  5.2**).
- Multi-user permissions: node modes and owners, access checks, setuid/setgid
  programs, `chmod`/`chown`/`setuid`/`setgid`/`getuid`/`getgid` (42..47),
  `/etc/passwd`, `id`, `chmod`, `chown`, `su` and `/bin/permtest` (**done,
  slice 5.4**).
- SMP, APIC/IOAPIC timers, dynamic linker,
  POSIX threading (clone), signals expanded.
- USB: UHCI host controller, device/hub enumeration, HID boot keyboard and
  the `lsusb` shell command (**done, slice 5.5**; remaining: more transfer
  types, hubs beyond depth 2).
- USB mass storage: Bulk-Only Transport (CBW/CSW), SCSI `INQUIRY`/`TEST UNIT
  READY`/`READ CAPACITY (10)`/`READ`/`WRITE (10)`/`SYNCHRONIZE CACHE`,
  `usb_bulk_transfer` with chained TDs, block device `usb0`, QFS1 on a USB
  disk and a fifth QEMU session (**done, slice 5.9**).
- Bluetooth host stack: HCI, L2CAP, SDP client/server, RFCOMM, virtual HCI
  controller and USB HCI transport hooks (**done, slice 5.6**; remaining:
  GATT and real Bluetooth hardware validation).
- ACPI power management: RSDP/RSDT/XSDT/FADT/DSDT discovery, DSDT `_S5_`
  sleep type, `poweroff` via PM1a_CNT, `reboot` via the FADT reset register
  (8042 fallback), `acpi`/`poweroff` commands and ninth/tenth QEMU sessions
  (**done, slice 6.3**; remaining: suspend states, AML interpreter, CPU
  frequency).
- Portability: factor `arch/x86_64` cleanly, explore riscv64/arm64; LTS
  branch `v0.1-stable` backports.
