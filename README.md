# QimingOS

QimingOS is a from-scratch hobby operating system with its own kernel, written in
C and x86-64 assembly. It is developed in the open so that anyone can study it,
modify it, and build their own distribution from it — the same model the Linux
kernel and its distributions follow.

![QimingOS booting in QEMU](docs/boot.png)

- License: **GPL-2.0-only** (see [LICENSE](LICENSE))
- Target: x86-64 PC, BIOS boot, QEMU `qemu-system-x86_64`
- Status: early boot + kernel services; M2 user mode in progress — ring 3,
  per-process address spaces, SYSCALL entry, static ELF64 loader, user-mode
  fault isolation, `fork`/`execve`/`wait4` (the kernel boots `/sbin/init`
  from the ramfs as pid 1 and waits for it), a ramfs/VFS mounted from an
  embedded initrd reachable from user space through the file syscalls
  (`read`, `write`, `open`, `close`, `stat`, `fstat`, `lseek`, `openat`,
  `getcwd`, `chdir`, `getdents64`), pipes and descriptor redirection
  (`pipe`, `dup2`, `-EPIPE`, pipe ends inherited across `fork`/`execve`, a
  pipe demo in `/sbin/init`), a block layer (ramdisk `ram0`, ATA PIO `ata0`
  and `ata1`, SATA behind an AHCI controller as `ahci0`, NVMe as `nvme0`, virtio-blk as `vblk0`, and USB mass storage as `usb0`), a persistent **QFS1** filesystem on the second IDE disk
  (`build/data.img`, mounted at `/disk` — files survive a reboot) with the
  `mkdir`/`unlink` syscalls, signal delivery (`kill`, `SIGCHLD` on child
  exit; `gettimeofday`, `fchdir`, `waitpid`), signal handlers (`sigaction`
  with `SIG_DFL`/`SIG_IGN`/user handlers, `sigreturn`, `SIGINT` from Ctrl-C
  in console reads returning `-EINTR`), a heap (`brk`) and anonymous private `mmap`/`munmap`
  mappings for user processes, `/dev` character-device nodes (`/dev/null`,
  `/dev/zero`, console aliases and `/dev/mem`) with the `ioctl` syscall
  (`TIOCGWINSZ`), the `rename`/`uname` syscalls (files can be renamed on
  ramfs and QFS1, including replacing an existing file), job control
  (`SIGSTOP`/`SIGTSTP`/`SIGCONT`, `wait4` `WNOHANG`/`WUNTRACED`/`WCONTINUED`,
  Ctrl-Z, and `sh` `&`/`jobs`/`fg`/`bg`), loadable kernel modules
  (`insmod`/`rmmod`/`lsmod`, ELF64 relocatable objects such as
  `/lib/modules/hello.ko`), PCI enumeration and polled e1000, e1000e, RTL8139
  and virtio-net network drivers with ARP, ICMP `ping` and DHCP (`lspci`, `net`, `dhcp`,
  `ping` shell commands), host-name resolution (`/etc/hosts` plus UDP DNS A queries
  to the DHCP DNS server, `gethostbyname` and `dns HOSTNAME`), a small
  AF_INET socket layer (`socket`/`bind`/`connect`/`sendto`/`recvfrom`/`listen`/`accept`:
  UDP sockets, a TCP client and a TCP listener) with a `wget` HTTP/1.0 client
  that accepts host names, multi-user permissions (12-bit file modes,
  owner/group/other checks, `chmod`/`chown`, setuid/setgid programs,
  `/etc/passwd`, `id`, `su`), a USB UHCI host controller with device
  enumeration, hub support and a HID boot keyboard (`lsusb`), a Bluetooth
  host stack (HCI, L2CAP, SDP, RFCOMM) over a virtual controller with a USB
  HCI transport hook (`bt`, `btsdp`, `btrfcomm`), a minimal ACPI
  power-management layer (RSDP/RSDT/FADT/DSDT discovery, `_S5_` sleep type,
  `acpi`, `poweroff` and `reboot` via the ACPI reset register), a legacy
  virtio-blk-pci block driver (`vblk0`), and userland
  programs from the separate
  [qiming-userland](https://github.com/917854188/qiming-userland) repository
  (`sh` with `|` pipelines and `<`/`>`/`>>` redirections, `echo`, `cat`, `ls`,
  `rm`, `mkdir`, `kill`, `cp`, `touch`, `head`, `tail`, `wc`, `grep`, `sleep`,
  `qpm`, `mv`, `uname`, `wget`, `tcpserv`, `id`, `chmod`, `chown`, `su` —
  a package-manager prototype that installs/removes the demo `hello` package
  from the `/repo` repository embedded in the initrd — packed into the initrd
  as `/bin/*`) work today
  (v0.1 not released yet)

## Repository layout

```
boot/       stage1 (512-byte MBR) and stage2 (real-mode -> long-mode loader)
kernel/     freestanding kernel: console, serial, GDT/IDT, PIC/PIT, keyboard,
            physical/virtual memory, heap, scheduler, processes, ELF64 loader,
            ramfs/VFS, QFS1 on-disk filesystem, block layer (ramdisk, ATA PIO, AHCI, NVMe, virtio-blk, USB mass storage),
            PCI networking (pci.c, net.c: e1000, e1000e, RTL8139 and virtio-net), DNS resolver (dns.c), socket layer (sock.c),
            USB UHCI host controller, HID keyboard and mass storage (usb.c, usbmsd.c), Bluetooth host
            stack (bt.c), ACPI power management (acpi.c),
            loadable kernel modules (module.c, modules/hello.c), SYSCALL
            entry, self-tests
user/       freestanding ring-3 programs: init.c (/sbin/init, started at boot),
            hello.c (/bin/hello, loaded by execve), sigtest.c (/bin/sigtest,
            signal/small-syscall checks), heaptest.c (/bin/heaptest, brk/mmap
            checks), devtest.c (/bin/devtest, /dev and ioctl checks),
            sighandler.c (/bin/sighandler, signal handler and Ctrl-C checks),
            jobtest.c (/bin/jobtest, stopping-signal and wait4 checks),
            socktest.c (/bin/socktest, socket-layer checks), permtest.c
            (/bin/permtest, permission checks), fault.c (crash demo) with
            their linker script
include/uapi/qiming/  public user/kernel ABI headers
tools/      mkimage.py (disk image builder), mkiso.py (El Torito CD image
            builder), mkinitrd.py (ramfs builder), mkfs.py (QFS1 data disk
            image), mkpkg.py (`.qpk` package and repository builder, used for
            the `/repo` demo), mkrelease.sh (release set: images, tarballs,
            notes, SHA256SUMS, optional gpg signature), setup-server.sh
            (dev box setup)
scripts/    test.py (headless QEMU test suite), screenshot.sh (headless VGA
            capture), ppm2png.py (screenshot convert)
docs/       architecture, boot protocol, syscall ABI, release and distro model
distro/     minimal/ example distro recipe: build.sh builds the kernel, the
            userland, a welcome .qpk package and a bootable ISO in one command
```

## Building and testing

Development happens on a Linux machine (Debian/Ubuntu recommended). Run
`tools/setup-server.sh` once to install the toolchain, then:

```sh
make            # build build/qiming.img and build/data.img (QFS1 data disk)
make iso        # build build/qiming.iso, an El Torito CD wrapping qiming.img
make run        # boot it in QEMU with both disks (serial output on the terminal)
make test       # run the headless QEMU self-test suite
make release    # build a release set (images, tarballs, checksums) in build/release
```

The ISO boots with `qemu-system-x86_64 -cdrom build/qiming.iso -boot d`;
stage1 detects the memory-loaded CD image and relocates stage2 without INT 13h
(see [docs/boot-protocol.md](docs/boot-protocol.md)).

For a ready-made distribution image in one command, run
`distro/minimal/build.sh`: it builds the kernel, the userland, a `welcome`
`.qpk` package and `distro/minimal/out/qiming-minimal.iso` (plus
`manifest.txt`/`SHA256SUMS`), then smoke-boots the ISO in QEMU. The recipe
uses its own Kconfig-style config and an initrd overlay (`INITRD_OVERLAY` in
the Makefile, merged by `tools/mkinitrd.py`); see
[distro/minimal/README.md](distro/minimal/README.md) for the outputs and how
to fork it.

`tools/mkinitrd.py` packs the ramfs as a QIR1 archive and stores it as an
LZ4 block behind a `QILZ` header (`kernel/vfs.c` unpacks it at boot), which
keeps the default kernel image around 205 KiB despite the embedded 38-file
initrd.

`make defconfig` writes a default `.config`, `make menuconfig` toggles the
five `Kconfig` symbols (`USERLAND`, `DEMO_REPO`, `EMBEDDED_TESTS`, `DEV`,
`QFS`), `make oldconfig` keeps answers and adds new symbols, and
`make mrproper` removes `.config` plus the build directory. With no
`.config` every symbol takes its default (the full build); turning all five
off gives a tiny build with a 6-file initrd and a ~150 KB kernel that boots
to the kernel shell. See [docs/kconfig.md](docs/kconfig.md).

The example loadable kernel module is packed as `/lib/modules/hello.ko`.
In the kernel shell, `insmod /lib/modules/hello.ko` loads it and registers
the `hello [ARG]` command; `lsmod` lists loaded modules and `rmmod hello`
runs its exit function and unloads it. See [kernel/modules/hello.c](kernel/modules/hello.c).

Networking: `lspci` lists PCI devices and `net` shows the active NIC (the
polled e1000 driver for QEMU's default NIC, the e1000e driver for
`-device e1000e`, the RTL8139 driver for `-device rtl8139`, or the legacy
virtio-pci driver for `-device virtio-net-pci`; MAC
`52:54:00:12:34:56` in the tests) and IPv4 state. `dhcp` runs the DHCP
client against QEMU's user-mode network and `ping 10.0.2.2` sends ICMP echo
requests; the driver is polled and ARP/ICMP/DHCP run in the kernel. A small
AF_INET socket layer (syscalls `socket`/`bind`/`connect`/`sendto`/`recvfrom`,
`listen`/`accept`: UDP sockets, a TCP client and a TCP listener) is also in
tree: from ring 3, `run /bin/wget http://10.0.2.2:8000/hello.txt /dl.txt`
downloads a file from a host HTTP server through QEMU slirp,
`run /bin/tcpserv 18080` listens on port 18080 and echoes one connection
(reachable from the host with QEMU's `hostfwd` port forward), and
`/bin/socktest` exercises the socket syscalls against host HTTP and
UDP-echo servers (see
`docs/syscall-abi.md` and [docs/roadmap.md](docs/roadmap.md), M5).

Host names: `dns HOSTNAME` resolves through `/etc/hosts` (`localhost`,
`host`) or an A-record query to the DHCP DNS server (`10.0.2.3` under QEMU
slirp; try `dns example.com` after `dhcp`), and `wget` accepts
`http://HOST[:PORT]/PATH` using syscall 39 `gethostbyname`.

Permissions: every VFS node carries a 12-bit mode and an owner uid/gid (QFS1
entries store them on disk). The kernel runs processes as root (0:0); `id`
prints the current credentials, `/etc/passwd` lists `root` (0:0) and `user`
(1000:1000), `chmod`/`chown` change mode and owner, and `su user [CMD...]`
switches to uid/gid 1000 (`/bin/su` is setuid root, mode 04755). `fork` and
`execve` inherit credentials and set-user-ID/set-group-ID program bits apply
on `execve`; syscalls 42..47 are `getuid`, `getgid`, `setuid`, `setgid`,
`chmod` and `chown`.

Power management: `kernel/acpi.c` finds the ACPI tables at boot (RSDP in the
EBDA or the `0xE0000`-`0xFFFFF` BIOS area, then the RSDT/XSDT, FADT and
DSDT) and logs them (`[ ok ] acpi: RSDP ...`). `acpi` dumps the tables, PM1
control ports, the DSDT `_S5_` sleep types and the FADT reset register;
`poweroff` writes `SLP_TYP<<10 | SLP_EN` to PM1a_CNT (and PM1b_CNT when
present) so QEMU shuts down cleanly, and `reboot` uses the ACPI reset
register when firmware provides one, falling back to the 8042
keyboard-controller reset pulse.

USB: the Intel PIIX3 UHCI controller (the QEMU default at `00:01.2`,
`8086:7020`) is driven by `kernel/usb.c`. `lsusb` lists the attached
devices; with QEMU started as `-usb -device usb-kbd -device usb-mouse`
it finds the keyboard and the mouse behind QEMU's automatic root hub.
`usb_enumerate` assigns addresses through control transfers, reads
device/configuration descriptors and strings, and the first HID boot
keyboard gets an interrupt-IN transfer descriptor; key presses are
translated to ASCII and fed into the same input ring as the PS/2
keyboard. The controller is polled from the timer tick (`usb_poll`).

Bluetooth: `kernel/bt.c` implements a host stack over a transport interface
(`bt_register_transport`): HCI command/event transport, L2CAP (signalling
and dynamic channels), an SDP client/server and RFCOMM (multiplexer and
DLCI channels). QEMU has no emulated Bluetooth radio, so `bt_init` registers
a virtual controller with a simulated peer (BD_ADDR `02:51:49:00:00:01`,
an SDP Serial Port service and an RFCOMM echo); `bt`, `btsdp` and
`btrfcomm` exercise the stack from the kernel shell. `usb.c` recognises a
USB Bluetooth primary controller (class `E0/01/01`), registers a `USB HCI`
transport and drives its control/interrupt/bulk endpoints, but no such
device is available in QEMU to test against.

`build/data.img` is a 512 KiB QFS1 filesystem attached as the second IDE disk
(`ata1`) and mounted at `/disk` at boot. The kernel shell's `mkfs [DEV]` and
`mount [DEV]` commands format/remount it; userland `rm`/`mkdir` and the file
syscalls operate on it through the VFS.

With `-device ich9-ahci,id=ahci -device ide-hd,drive=ahcidisk,bus=ahci.0`
the same image comes up as `ahci0` through the polled AHCI driver
(`kernel/ahci.c`), found by PCI class `01/06/01`, and QFS1 mounts it at
`/disk` just like `ata1`; `lsblk` lists the device and `blkread ahci0 0`
reads its superblock.

With `-drive if=none,id=usbdisk,format=raw,file=... -device
usb-storage,drive=usbdisk` a QFS1 image attached as a USB mass-storage
device appears as `usb0` through the Bulk-Only Transport driver
(`kernel/usbmsd.c`, interface class `08/06/50`), which mounts it at `/disk`
when no other QFS1 volume was found; `lsblk` lists `usb0` and `blkread
usb0 0` reads its superblock.

With `-drive if=none,id=nvmedisk,format=raw,file=... -device
nvme,id=nvme0,serial=QIMING0 -device nvme-ns,drive=nvmedisk,bus=nvme0` the
same image comes up as `nvme0` through the polled NVMe driver
(`kernel/nvme.c`), found by PCI class `01/08/02`; namespace 1 is registered
as a 512-byte block device and QFS1 mounts it at `/disk`; `lsblk` lists
`nvme0` and `blkread nvme0 0` reads its superblock.

With `-drive if=none,id=vblkdisk,format=raw,file=... -device
virtio-blk-pci,drive=vblkdisk` the same image comes up as `vblk0` through
the legacy virtio-blk driver (`kernel/virtioblk.c`, PCI `1af4:1001`); QFS1
mounts it at `/disk`, `lsblk` lists it and `blkread vblk0 0` reads its
superblock.

With `-drive if=none,id=vblkdisk,format=raw,file=... -device
virtio-blk-pci,drive=vblkdisk` the same image comes up as `vblk0` through
the legacy virtio-blk driver (`kernel/virtioblk.c`, PCI `1af4:1001`); QFS1
mounts it at `/disk`, `lsblk` lists it and `blkread vblk0 0` reads its
superblock.

With `-drive if=none,id=vblkdisk,format=raw,file=... -device
virtio-blk-pci,drive=vblkdisk` the same image comes up as `vblk0` through
the legacy virtio-blk driver (`kernel/virtioblk.c`, PCI `1af4:1001`); QFS1
mounts it at `/disk`, `lsblk` lists it and `blkread vblk0 0` reads its
superblock.

With `-drive if=none,id=vblkdisk,format=raw,file=... -device
virtio-blk-pci,drive=vblkdisk` the same image comes up as `vblk0` through
the legacy virtio-blk driver (`kernel/virtioblk.c`, PCI `1af4:1001`); QFS1
mounts it at `/disk`, `lsblk` lists it and `blkread vblk0 0` reads its
superblock.

Documentation:

- [docs/architecture.md](docs/architecture.md) — design overview
- [docs/kconfig.md](docs/kconfig.md) — kernel configuration (Kconfig, tiny builds)
- [docs/boot-protocol.md](docs/boot-protocol.md) — boot chain and `boot_info`
- [docs/syscall-abi.md](docs/syscall-abi.md) — user/kernel ABI (v1 draft, process, file and signal syscalls implemented)
- [docs/open-source-model.md](docs/open-source-model.md) — releases, distributions,
  governance and how to fork
- [docs/package-format.md](docs/package-format.md) — `.qpk` package format and `qpm` prototype
- [docs/release.md](docs/release.md) — release tooling, artifacts, signing and workflow
- [docs/roadmap.md](docs/roadmap.md) — milestones M0–M5 and release criteria
- [docs/testing.md](docs/testing.md) — QEMU test suite and boot debugging
- [CHANGELOG.md](CHANGELOG.md) — user-visible changes

## User space

The System V ABI used by the kernel is specified in
[docs/syscall-abi.md](docs/syscall-abi.md); the shared headers live under
[include/uapi/qiming/](include/uapi/qiming/). The userland utilities —
`sh`, `echo`, `cat`, `ls`, `rm`, `mkdir`, `kill`, `cp`, `touch`, `head`,
`tail`, `wc`, `grep`, `sleep`, `qpm`, `mv`, `uname`, `wget`, `tcpserv`, `id`,
`chmod`, `chown`, `su` on a small freestanding C
library — are developed in the separate repository
[qiming-userland](https://github.com/917854188/qiming-userland). Clone it
next to the kernel tree (`../qiming-userland`, or point `USERLAND_DIR` at it)
and `make` packs `/bin/sh`, `/bin/echo`, `/bin/cat`, `/bin/ls`, `/bin/rm`,
`/bin/mkdir`, `/bin/kill`, `/bin/cp`, `/bin/touch`, `/bin/head`, `/bin/tail`,
`/bin/wc`, `/bin/grep`, `/bin/sleep`, `/bin/qpm`, `/bin/mv`, `/bin/uname`,
`/bin/wget`, `/bin/tcpserv`, `/bin/id`, `/bin/chmod`, `/bin/chown` and
`/bin/su` into the initrd; the shell command
`run /bin/sh` then starts the ring-3 shell. The initrd also carries the
example loadable kernel module `/lib/modules/hello.ko` (loaded with the
kernel shell's `insmod`). The embedded `/bin/heaptest` (no
userland checkout needed) exercises `brk`, `mmap` and `munmap` from ring 3:
run `run /bin/heaptest` in the shell, `/bin/devtest` checks the `/dev`
character devices and `ioctl` (`run /bin/devtest`), `/bin/jobtest` checks
stopping signals and the `wait4` job-control options (`run /bin/jobtest`),
`/bin/socktest` checks the socket layer (`run /bin/socktest UDP_PORT TCP_PORT
CLOSED_PORT`), and `/bin/sighandler`
exercises `sigaction` handlers and Ctrl-C (`run /bin/sighandler`). The initrd also carries the `/repo`
demo repository; `run /bin/qpm install hello` installs `/usr/bin/qhello` and
`/usr/share/qhello.txt` into the ramfs. The
kernel still runs its own serial shell for debugging and tests.

## Contributing

Everyone is welcome to send patches. See [CONTRIBUTING.md](CONTRIBUTING.md) for
the workflow (git + Developer Certificate of Origin, **no copyright
assignment**), coding style, and test expectations. Big changes should start as
an RFC issue. Maintainers are listed in [MAINTAINERS](MAINTAINERS).

## Distributions

QimingOS follows the kernel/distribution split: this repository contains the
kernel, boot protocol and tooling only. Anyone may take a tagged release, change
it, and publish their own distribution under its own name. See
[docs/open-source-model.md](docs/open-source-model.md) and
[docs/boot-protocol.md](docs/boot-protocol.md) for the rules that make this
possible.
