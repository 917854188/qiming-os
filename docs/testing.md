# Testing QimingOS

All testing is headless and scriptable — designed to run on a plain Linux
server or CI runner (no display needed).

## Quick run

```sh
make                 # build build/qiming.img
make test            # headless QEMU self-test (scripts/test.py)
make run             # interactive: serial output on stdout
```

`scripts/test.py` starts `qemu-system-x86_64` with the raw image attached as a
drive, `-display none -serial stdio -monitor none -no-reboot`, and boots it
twice. The first session waits for the `qiming> ` prompt, drives the serial
shell (`about`, `dmesg`, `mem`, `e820`, `uptime`, `sleep 100`, `echo`, an
unknown command, `threads`, `demo`, `selftest`, `ls /`, `cat /etc/motd`,
`lsblk`, `blkread ata0 64 1`, `runuser`, `runfault`, the userland `run`
commands described below, the QFS data-disk scenarios, `run /bin/sigtest`,
`run /bin/kill 9999`, `run /bin/heaptest` and `panic`), and checks the
boot log (including the ramfs, block-layer and QFS boot lines), the high
physmap, the log ring buffer, the ramfs files, the block devices, the QFS data
disk and the selftest results. At boot the kernel starts `/sbin/init` from the ramfs as pid 1 and
waits for it before starting the shell: the suite checks nine boot-log lines
from it (hello from ring 3, `getpid` = 1, a forked child exiting 42, `wait4`
status 10752, a forked child that `execve`s `/bin/hello` with an argv,
`wait4` status 0, a `fork` + `dup2` + `execve("/bin/echo")` pipe demo whose
parent reads `hello via pipe` from the pipe, and `/sbin/init exited with
status 0`). `runuser` loads and
runs `/sbin/init` again from the shell: the suite checks that it starts as
pid 5, reports its pid, forks and reaps three children (pids 6, 7 and 8),
sleeps with `nanosleep`, exits with status 0, and that the shell is running
again afterwards. A second `runuser` checks that process slots and page
tables are reusable (pid 9, children 10, 11 and 12). `runfault` runs a ring-3 program
that dereferences a bad pointer: it must print `user fault`, be killed with
SIGSEGV (status 139) and leave the shell alive. When the initrd carries the
userland programs (built from the separate `qiming-userland` repository, 28
ramfs files instead of 11), the suite drives those too: `run /bin/echo`,
`run /bin/cat /etc/motd`, `run /bin/ls /bin` and `run /bin/ls -l /etc`,
`run /bin/sh -c "echo sh-works; ls /bin"` (builtin plus a forked command),
`sh -c "exit 7"`, `sh -c "nosuchcmd"` (exit 127), `sh -c "cd /etc; pwd; ls"`
and `cat /nope` (exit 1), that a missing program is reported without spawning
a process, an interactive `run /bin/sh` session (`$ ` prompt, `echo`, `cd`,
`pwd`, `ls`, a missing file, an unknown command and `exit 5` propagating to
`run`), bare command names resolving in `/bin` (`run echo bare-name-ok`),
and pipes/redirections in `sh` (`echo | cat` through a kernel pipe,
`>` writing a ramfs file read back by `cat`, `>>` append plus `<` input
redirection, a three-stage pipeline, and the last pipeline stage setting the
shell exit status). `run /bin/sigtest` (an embedded ring-3 program that needs
no userland) exercises signals and the small syscalls: it forks a child that
spins in `sched_yield()`, sleeps 20 ms and kills it with `SIGTERM` (the
kernel logs `[signal] pid N (sigtest): killed by signal 15 (status 143)`),
forks a child that kills itself with `SIGUSR1` (status 138), checks `waitpid`
status 1792 for a child exiting 7, `kill(9999, SIGTERM) == -ESRCH`,
`kill(getpid(), 0) == 0`, `open("/etc")` + `fchdir` + `getcwd` == `/etc`, and
`gettimeofday` returning a sane `tv_usec`; it prints `sigtest: 6 passed, 0
failed` and exits 0. `run /bin/kill 9999` checks that the userland `kill`
utility reports `kill: 9999: no such process` and exits 1. `run /bin/heaptest`
(embedded ring-3 program, works without a userland checkout) exercises `brk`,
`mmap` and `munmap`: it checks the initial break (page aligned), growing the
heap with zero-filled pages, write/read-back, shrinking and regrowing with
freshly zeroed pages, `brk` below the start failing with `-ENOMEM`, anonymous
`mmap` zero fill and writes, two mappings not overlapping, `munmap` making a
hole reused by the next `mmap`, invalid arguments returning `-EINVAL`, a
forked child that faults (`SIGSEGV`, status 11) on an unmapped page, and a
`fork` child seeing a private copy of the heap; it prints `heaptest: 11 passed,
0 failed` and exits 0. When the userland is present, the coreutils are checked
too: `run /bin/cp /etc/motd /tmpcopy.txt` then `run /bin/cat /tmpcopy.txt`
(copied contents read back), `run /bin/touch /touched.txt` plus `run /bin/ls /`
(empty file visible), `run /bin/sh -c "echo one > /lines.txt; echo two >>
/lines.txt; echo three >> /lines.txt"` (sh redirections, one forked child per
redirected builtin), `run /bin/head -n 2 /lines.txt` (first two lines only),
`run /bin/wc -l /lines.txt` (`3 /lines.txt`), `run /bin/grep two /lines.txt`
(status 0) and `run /bin/grep missing /lines.txt` (status 1), and
`run /bin/sleep 1` (the host measures about a second). The package manager is
exercised against the demo repository embedded in the initrd as `/repo`
(`index.json` plus `pool/hello/hello-1.0.0-x86_64.qpk`, built by
`tools/mkpkg.py`): `run /bin/qpm list` (nothing installed yet),
`run /bin/qpm install hello` (verifies the index SHA-256, the ustar headers,
`meta.json` and the payload SHA-256, then installs `/usr/bin/qhello` and
`/usr/share/qhello.txt`), `run /usr/bin/qhello` (the installed program runs
from the ramfs: `hello: from execve, argc=1`), `sh -c "cat
/usr/share/qhello.txt"`, `run /bin/qpm list` (shows `hello 1.0.0`),
`run /bin/qpm install nosuch` (`package not found`, status 1) and
`run /bin/qpm remove hello` followed by `run /bin/ls /usr/bin` (the payload
files and the installed record are gone). The `/dev` character devices and
`ioctl` are checked next: the boot log must list `dev: /dev/null, /dev/zero,
/dev/console, /dev/tty, /dev/tty0, /dev/ttyS0, /dev/kbd0, /dev/mem`;
`run /bin/devtest` (embedded ring-3 program, no userland needed) reports
`devtest: 11 passed, 0 failed` after checking `/dev/null` reads/writes,
`/dev/zero` zero fills, `ioctl(TIOCGWINSZ)` returning 25x80 on the console
and `/dev/tty`, `-ENOTTY` on `/dev/null`, `stat` reporting `S_IFCHR`,
access-mode checks (`-EBADF`), `/dev/mem` reads failing with `-EPERM`,
`unlink("/dev/null")` failing with `-EPERM` and `lseek` returning
`-ESPIPE`; `run /bin/ls /dev` lists the nodes;
`sh -c "head -c 16 /dev/zero | wc -c"` pipes 16 zero bytes through a kernel
pipe and prints `16`; and `sh -c "echo hi > /dev/null; cat /dev/null"`
succeeds without printing `hi`.
Signal handlers and Ctrl-C are checked with `/bin/sighandler`: `run
/bin/sighandler` (embedded ring-3 program) reports `sighandler: 4 passed, 0
failed` (a `SIGUSR1` handler runs and `sigreturn` resumes the interrupted
child; `SIG_IGN` survives `SIGUSR2`; an unhandled `SIGTERM` still kills with
status 15; `sigaction` reports the previous handler and the action can be
restored to `SIG_DFL`) and then `run /bin/sighandler -c` waits for Ctrl-C;
the test writes a raw `0x03` byte to the serial console, the kernel echoes
`^C`, queues `SIGINT` on the reading process, the `SIGINT` handler runs and
`read` returns `-EINTR`.
The rename/uname slice is checked with `/bin/uname -a` (`QimingOS qiming
0.1.0 M3 slice 2.3 x86_64`), `sh -c "echo before > /oldname.txt; mv
/oldname.txt /newname.txt; cat /newname.txt"` (the renamed file still reads
`before`, `ls /` shows `newname.txt` and not `oldname.txt`), an `mv` that
replaces an existing file (`echo first > /a.txt; echo second > /b.txt; mv
/a.txt /b.txt; cat /b.txt` prints `first`), `mv` of a `/disk` file with
`cat`/`ls` confirming the rename on QFS1, `tail -n 1` from `sh` and `run
/bin/tail -n 1 /etc/motd`, and the renamed `/disk/kept.txt` is read back
after the reboot in the second QEMU session.
The job-control slice is checked with `/bin/jobtest` (embedded ring-3
program): `run /bin/jobtest` reports `jobtest: 5 passed, 0 failed` after
checking that `SIGSTOP` stops a child (reported with `wait4(WUNTRACED)`),
`SIGCONT` resumes it, `SIGTSTP` stops it and `WCONTINUED` reports
`0xffff`, `SIGKILL` wakes and kills a stopped child, `wait4(WNOHANG)`
returns 0 while the child runs and its exit status later, and a child
ignoring `SIGTSTP` is not stopped. With the userland present, `sh` job
control is exercised too: `run /bin/sh -c "sleep 1 & sleep 2; jobs"`
reports `[1] Done sleep 1`, `run /bin/sh -c "sleep 2 & jobs"` reports
`[1] Running sleep 2`, and an interactive `run /bin/sh` session sends
Ctrl-Z while `cat` waits for input (the kernel echoes `^Z`, the shell
prints `[1] Stopped cat`), `jobs` lists `[1] Stopped cat`, `fg %1`
prints `[1] cat` and resumes it (a line typed afterwards is echoed and
read), then Ctrl-C kills the foreground `cat` (`sh: killed by signal
2`) and `exit 0` returns to the kernel shell.
Loadable kernel modules are checked with the kernel shell: `ls /lib/modules`
lists `hello.ko`; `insmod /lib/modules/hello.ko` loads the ELF64 relocatable
object, runs its init and prints `[hello.ko] init` and `[module] loaded hello
(`; `lsmod` lists the loaded module; `hello` and `hello again` call the
module's registered command (call 1, then call 2 with `arg: again`); a second
`insmod` is rejected (`[module] hello: already loaded`, `insmod: ...:
failed`); `rmmod hello` runs the module exit and prints `[module] unloaded
hello`; `hello` then reports `unknown command`; `insmod
/lib/modules/missing.ko` fails; and `help` lists `insmod`/`rmmod`/`lsmod`.
PCI and networking are checked against QEMU's default e1000 NIC and slirp
user-mode network: `lspci` lists `8086:100e` as an `Ethernet controller`
(and the `8086:1237` host bridge); `net` shows
`net: e1000 at 00:03.0, mac 52:54:00:12:34:56, link up` and
`net: ip not configured`; `dhcp` prints
`net: dhcp: ip 10.0.2.15 netmask 255.255.255.0 gateway 10.0.2.2 dns 10.0.2.3`;
`net` then reports that lease; `ping 10.0.2.2` gets
`ping: reply from 10.0.2.2: seq 1 bytes=56 ttl=255 time 0 ms` and
`ping: 1 sent, 1 received, 0% loss`; and `ping 10.0.2.2 2` receives both
echo replies (`2 sent, 2 received, 0% loss`). The boot log check for
`[ ok ] net: e1000 at 00:03.0, ...` is part of the boot assertions.
The socket layer is checked with `/bin/socktest` against host HTTP and
UDP-echo servers started by `scripts/test.py` on `127.0.0.1` and reached
through QEMU slirp at `10.0.2.2`: `run /bin/socktest UDP_PORT TCP_PORT
CLOSED_PORT` reports `socktest: 12 passed, 0 failed` (socket creation and
bad domain/type errors, `bind` and `EADDRINUSE`, a UDP echo round trip, HTTP
over `write`/`read`, HTTP over `sendto`/`recvfrom`, EOF after FIN, and a
closed TCP port returning `-ECONNREFUSED`), then `run /bin/wget
http://10.0.2.2:TCP_PORT/hello.txt /dl.txt` prints `wget: HTTP/1.0 200 OK`
and `wget: saved 21 bytes to /dl.txt`, and `run /bin/cat /dl.txt` prints
`hello from the socket`.
The TCP server path is exercised with `run /bin/tcpserv 18080`: the test
suite starts QEMU with `-netdev user,id=net0,hostfwd=tcp:127.0.0.1:PORT-:18080`
and an explicit e1000 device, waits for `tcpserv: listening on port 18080`,
connects from the host, sends `ping over tcp`, half-closes and reads the echo
back, then checks `tcpserv: connection from`, the echoed payload, `tcpserv:
connection closed (13 bytes echoed)` and the exit status.
Host-name resolution is checked next: `dns 10.0.2.2` prints `dns:
10.0.2.2 -> 10.0.2.2`, `dns host` resolves from `/etc/hosts` to `10.0.2.2`,
`dns example.com` resolves an A record through the slirp DNS server, and
`run /bin/wget http://host:TCP_PORT/hello.txt /dlhost.txt` followed by
`run /bin/cat /dlhost.txt` fetch the same file by host name.
Multi-user permissions are checked with the embedded `/bin/permtest`:
`run /bin/permtest` reports `permtest: 5 passed, 0 failed` after checking the
initial `0:0` credentials and a `setgid`/`setuid` to 1000 (and that
`setuid(0)` then fails), the default modes (`/etc/motd` 0644, `/bin/sh` and
`/bin/cat` 0755, `/bin/su` 04755 root), `chmod`/`chown` updating `stat`, and
a uid-1000 child that may read its own file and `/bin/sh` but gets `-EACCES`
writing `/etc/motd` or `/bin/sh`, creating files in `/`, chowning or mkdir in
a root-owned directory, while a setuid-root `/bin/su --print-ids` elevates
it to uid 0.  With the userland present, `run /bin/id` prints `uid=0(root)
gid=0(root)`; `sh -c "echo x > /uf.txt; chmod 600 /uf.txt; chown 1000:1000
/uf.txt; ls -l /uf.txt"` prints `-rw------- 1000 1000        3  /uf.txt`;
`run /bin/su user /bin/id` prints `uid=1000(user) gid=1000(user)`; `run
/bin/su user /bin/chmod 600 /etc/motd` reports `operation not permitted`
and exits 1; and `run /bin/su user /bin/cat /etc/passwd` exits 0.
USB devices are checked at boot: QEMU is started with `-usb -device
usb-kbd -device usb-mouse`, the boot log must show `[ ok ] usb: UHCI at
00:01.2` with `2 port(s), 3 device(s)` plus `QEMU USB Keyboard`, `QEMU USB
Hub` and `QEMU USB Mouse`, and `lsusb` must list `0627:0001`, `QEMU USB
Keyboard`, `QEMU USB Mouse`, `[03/01/01]` and `[03/01/02]`.
Bluetooth is checked over the virtual HCI controller: the boot log must
show `[ ok ] bt: virtual HCI controller, BD_ADDR 02:51:49:00:00:01, HCI 0x0c,
LMP 0x0c, manufacturer 0x0051`; `bt` prints `bt: transport virtual HCI,
state up`, `bt: bd_addr 02:51:49:00:00:01`, `bt: l2cap: 6 channel(s), 0 open`
and the registered `Serial Port (0x1101)` service; `btsdp` opens PSM 0x0001,
finds one record and decodes `bt: sdp: service 0x00010000 "QimingOS RFCOMM"`
(`bt: sdp: ok (1 service(s) found)`); `btrfcomm` opens PSM 0x0003, brings up
DLCI 0 and DLCI 2 and echoes `hello-bt` (`bt: rfcomm: echoed "hello-bt"
(8 bytes)`).
A third QEMU session boots with `-netdev user,id=net0 -device
rtl8139,netdev=net0,mac=52:54:00:12:34:56` (the RTL8139 NIC instead of the
e1000); the boot log must report `[ ok ] net: rtl8139 at 00:03.0, mac
52:54:00:12:34:56, link up`, `dhcp` must obtain the `10.0.2.15` lease, `net`
must report `net: rtl8139 at` with the lease, and `ping 10.0.2.2` must print
`ping: reply from 10.0.2.2: seq 1 bytes=56` and `ping: 1 sent, 1 received,
0% loss` (four new checks).
A fourth QEMU session boots with the copied QFS1 disk behind `-device
ich9-ahci,id=ahci -device ide-hd,drive=ahcidisk,bus=ahci.0`; the boot log
must report `[ ok ] ahci: port 0:` with `ahci0 (1024 sectors)` in the block
summary and `qfs: mounted ahci0 at /disk`, `lsblk` must list `ahci0`,
`blkread ahci0 0` must print the QFS1 magic `51 46 53 31`, `run /bin/cat
/disk/kept.txt` must read a file written in the earlier IDE sessions, and
`run /bin/sh -c "echo ahci-ok > /disk/ahci.txt; cat /disk/ahci.txt"` must
round-trip through the SATA disk (six new checks).
A fifth QEMU session boots with a copy of the QFS1 disk behind `-device
usb-storage,drive=usbdisk` on the UHCI controller; the boot log must report
`[ ok ] usb-msd: usb0: QEMU HARDDISK (1024 sectors)` and `qfs: mounted usb0
at /disk`, `lsblk` must list `usb0`, `blkread usb0 0` must print the QFS1
magic `51 46 53 31`, `run /bin/cat /disk/kept.txt` must read a file written
in the earlier sessions, and `run /bin/sh -c "echo usb-ok > /disk/usb.txt;
cat /disk/usb.txt"` must round-trip through the USB disk (six new checks).
A sixth QEMU session boots with `-netdev user,id=net0 -device
e1000e,netdev=net0,mac=52:54:00:12:34:56` (the Intel 82574L NIC); the
boot log must report `[ ok ] net: e1000e at 00:03.0, mac
52:54:00:12:34:56, link up`, `dhcp` must obtain the `10.0.2.15` lease, `net`
must report `net: e1000e at` with the lease, and `ping 10.0.2.2` must print
`ping: reply from 10.0.2.2: seq 1 bytes=56` and `ping: 1 sent, 1 received,
0% loss` (four new checks).
A seventh QEMU session boots with a copy of the QFS1 disk attached as
namespace 1 behind `-device nvme,id=nvme0,serial=QIMING0 -device
nvme-ns,drive=nvmedisk,bus=nvme0`; the boot log must report `[ ok ] nvme:
controller at ` with `serial QIMING0` and `[ ok ] nvme: nvme0: QEMU NVMe
Ctrl (1024 sectors)`, plus `qfs: mounted nvme0 at /disk`; `lsblk` must list
`nvme0`, `blkread nvme0 0` must print the QFS1 magic `51 46 53 31`, `run
/bin/cat /disk/kept.txt` must read a persisted file, and `run /bin/sh -c
"echo nvme-ok > /disk/nvme.txt; cat /disk/nvme.txt"` must round-trip
through the NVMe disk (six new checks).
An eighth QEMU session boots with `-netdev user,id=net0 -device
virtio-net-pci,netdev=net0,mac=52:54:00:12:34:56` (the legacy virtio-pci
interface); the boot log must report `[ ok ] net: virtio-net at 00:03.0,
mac 52:54:00:12:34:56, link up`, `dhcp` must obtain the `10.0.2.15` lease,
`net` must report `net: virtio-net at` with the lease, and `ping 10.0.2.2`
must print `ping: reply from 10.0.2.2: seq 1 bytes=56` and `ping: 1 sent,
1 received, 0% loss` (four new checks).
A ninth QEMU session checks the ACPI boot log (`[ ok ] acpi: RSDP 0x`,
`[ ok ] acpi: S5 SLP_TYP`, `PM1a_CNT 0x0604`), runs `acpi` (FADT/DSDT, S5,
and either `acpi: reset register` or `acpi: no reset register`), then sends
`poweroff`: the console must show `acpi: powering off` and QEMU must exit
with status 0. A tenth session boots and sends `reboot`: `rebooting...`
must appear and QEMU must exit with status 0 under `-no-reboot` (four new
checks).
An eleventh QEMU session boots with `-drive if=none,id=vblkdisk,format=raw,file=... -device virtio-blk-pci,drive=vblkdisk` (the legacy virtio-pci
interface); the boot log must report `[ ok ] virtio-blk: controller
1af4:1001 at ...` and `[ ok ] virtio-blk: vblk0 (1024 sectors)`, QFS1 must
mount it at `/disk` (`[ ok ] qfs: mounted vblk0 at /disk`), `lsblk` must
list `vblk0` with 1024 sectors, `blkread vblk0 0` must show the `51 46 53
31` superblock magic, `run /bin/cat /disk/kept.txt` must print `moved` and a
`/bin/sh -c` write and read-back of `/disk/vblk.txt` must print `vblk-ok`
(six new checks).
A twelfth QEMU session attaches a generated 66597-sector FAT32 volume on
the second IDE disk (a temporary `qiming-fat-*.img` holding `HELLO.TXT`, a
`DOCS` sub-directory with `NOTE.TXT`, and the label `QIMINGFAT`); the boot
log must list `ata1 (66597 sectors)`, `fatls ata1` must print the volume
header and both root entries with `<DIR>` for `DOCS`, `fatcat ata1
/HELLO.TXT` must print `hello fat32`, `fatls ata1 /DOCS` must show
`NOTE.TXT`, `fatcat ata1 /DOCS/NOTE.TXT` must print `fat directory ok`,
and `fatcat ata1 /NOPE.TXT` must report `fat: cannot open` (six new checks).
`scripts/test.py` copies `build/data.img` (the QFS1 image made by the
`Makefile`) into a private temporary file and attaches it as the second IDE
drive, so a test run never dirties the checkout. The suite checks that the
boot log reports `qfs: mounted ata1 at /disk` and `ls /` lists `disk/`, then
drives the ring-3 userland over the data disk: `sh -c "echo hello disk >
/disk/note.txt"` creates a file through redirection and `cat /disk/note.txt`
reads it back; `>>` append rewrites the file; overwriting a longer file with
a shorter one truncates the old contents (`xy`, no leftover bytes); `cd
/disk` plus a relative redirection creates `rel.txt`; `rm /disk/tmp.txt`
removes a file via `unlink`; `rm /disk/note.txt` makes it disappear from
`ls /disk`; `rm` on a missing file reports `ENOENT`; `mkdir` creates a
directory in the ramfs (`ls /` shows it), `mkdir` on an existing path or
directory reports `EEXIST`, and `rm` refuses to remove a directory
(`EISDIR`). The first session then ends with `panic` (full register dump, CPU
halted). The second session boots again on the **same** data image: `cat
/disk/rel.txt` and `cat /disk/trunc.txt` must still return their content after
the reboot, and `ls /disk` must show the surviving files while `note.txt` and
`tmp.txt` stay removed — the persistence test. The second session also sends
`fault` and checks the `#PF` diagnostic (vector, faulting RIP, `CR2=0`) and
the register dump. The suite reports `X passed, Y failed` and exits non-zero
if any check fails. QEMU is killed at the end.

By default each QEMU instance gets `-m 2048M` (the M1 acceptance target) and
reports 249 checks (with the userland checkout; the kernel-only build
without it is not part of the automated matrix). Set `QEMU_MEM` to run another
size, e.g. `QEMU_MEM=1536M`
(248 checks; the 1.5 GiB case regression-tests the partial 1 GiB chunk of the
high physmap) or `QEMU_MEM=1024M` (247 checks). Guest RAM above 1 GiB is only mapped when the machine has it;
with 512 MiB or less the high-memory selftest is reported as not applicable.
Host RAM: QEMU's guest memory is committed lazily, so `-m 2048M` boots fine on
a 2 GiB build server with swap enabled (`scripts/test.py` also works with
`QEMU_MEM=1536M` without swap).

Requirements: `qemu-system-x86_64`, Python 3.8+, `make`, `gcc`, `ld`,
`objcopy`, `nasm`. On Debian/Ubuntu run `tools/setup-server.sh`. The
user-space programs come from a sibling checkout of
[qiming-userland](https://github.com/917854188/qiming-userland):
`Makefile` builds `$(USERLAND_DIR)` (default `../qiming-userland`) and packs
`/bin/sh`, `/bin/echo`, `/bin/cat`, `/bin/ls`, `/bin/rm`, `/bin/mkdir`,
`/bin/kill`, `/bin/cp`, `/bin/touch`, `/bin/head`, `/bin/tail`, `/bin/wc`,
`/bin/grep`, `/bin/sleep`, `/bin/qpm`, `/bin/mv`, `/bin/uname`,
`/bin/wget`, `/bin/tcpserv`, `/bin/id`, `/bin/chmod`, `/bin/chown` and
`/bin/su` into the initrd (38 ramfs files including the
embedded `/sbin/init`, `/bin/hello`, `/bin/sigtest`, `/bin/heaptest`,
`/bin/devtest`, `/bin/sighandler`, `/bin/jobtest`, `/bin/socktest`,
`/bin/permtest`, `/etc/hosts`, `/etc/motd`, `/etc/passwd`, the example module
`/lib/modules/hello.ko` and the `/repo` demo repository); without that
checkout it silently builds the kernel with only the embedded programs, the
example module, `/etc/passwd` and the `/repo` demo (15 ramfs files).
The same `Makefile`
builds `build/data.img` (QFS1, 64 entries × 64 KiB, 512 KiB data area) with
`tools/mkfs.py`; `make run` attaches it as the second IDE disk so the shell
starts with `/disk` mounted. `tools/mkpkg.py` builds the `/repo` demo
repository (`hello` 1.0.0: `index.json` and
`pool/hello/hello-1.0.0-x86_64.qpk`).

## Debugging boot problems

QEMU has no VGA output with `-display none`, so use one of:

```sh
# one-shot: boot headless, dump the VGA text screen, convert to PNG
scripts/screenshot.sh build/screen.png

# serial log to file
qemu-system-x86_64 -drive format=raw,file=build/qiming.img -m 2048M \
  -display none -serial file:/tmp/serial.log -monitor stdio -no-reboot

# capture the VGA text screen via the monitor, then convert PPM -> PNG
#   (qemu) screendump /tmp/screen.ppm
python3 scripts/ppm2png.py /tmp/screen.ppm build/screen.png

# CPU exceptions, interrupts, instruction trace, resets
qemu-system-x86_64 ... -d int,cpu_reset,guest_errors -D /tmp/qemu.log
grep -n 'Triple\|new 0x' /tmp/qemu.log | head

# registers and memory at the hang (from the monitor)
#   (qemu) info registers
#   (qemu) xp /8i 0x00007c00
```

Stage2 has a tiny serial debug writer on COM1 (`serial_init`/`serial_putc`/
`serial_hex` in `boot/stage2.asm`); with `%define DEBUG_SERIAL` enabled it
prints `S2` + boot drive on entry and `!` + AH/DL on disk failure. It is off
by default so the kernel's serial console starts clean; uncomment the define
at the top of `boot/stage2.asm` when debugging boot problems.

## Writing a new test

- In-kernel checks (no userland required): add a case to `kernel/selftest.c`
  and report through the existing `selftest` command.
- Behaviour of the serial shell or interrupt-driven features: add a check in
  `scripts/test.py` using `wait_for()`, `wait_prompt()` and `command()`
  helpers. `command()` waits for the prompt to be the very last bytes on the
  serial line, because `dmesg` prints the log ring buffer, which contains
  earlier copies of the prompt text.
- Keep tests deterministic (avoid wall-clock-sensitive assertions beyond
  generous timeouts).
- The shell has a `fault` command (write to a null pointer) for exercising the
  `#PF` panic path; `panic` triggers a requested kernel panic.

## CI

`.github/workflows/ci.yml` checks out the `917854188/qiming-userland`
repository next to the kernel (into `qiming-userland/`, with
`USERLAND_DIR=qiming-userland`), runs a Kconfig smoke test (drives
`make menuconfig` non-interactively to turn all symbols off, builds, checks
the initrd is under 60 KB and boots the tiny image to the kernel shell),
then `make defconfig && make clean && make`, an ISO boot smoke test (`make
iso`, boots `qiming.iso` with `-cdrom build/qiming.iso -boot d` and checks
the ramfs mount and prompt), the minimal distro recipe
(`bash distro/minimal/build.sh`, which builds the kernel + userland +
`welcome` package out-of-tree into `distro/minimal/out/`, writes
`manifest.txt`/`SHA256SUMS`, boots `qiming-minimal.iso` and checks its
32-file ramfs and prompt) and `scripts/test.py` (at 2 GiB and 1.5 GiB guest
RAM) on every push to `main` and every pull request, and uploads the built
image as an artifact. Pushing a `v*` tag runs `.github/workflows/release.yml`
instead of the normal CI: it builds a release set with `tools/mkrelease.sh`
(images, tarballs, notes, `SHA256SUMS`), verifies the checksums and creates a
GitHub Release; locally the same script can be exercised with
`bash tools/mkrelease.sh --version 0.1.0-test --out build/release`.
See `docs/kconfig.md` for the configuration symbols.
Other hosts (Gitee, GitLab, self-hosted) can reuse the same two commands after
cloning `qiming-userland` beside the kernel tree.

Notes from the first CI bring-up (GitHub-hosted `ubuntu-26.04`, GCC 15+,
QEMU 10.2.1, NASM 3.01):

- The kernel **must not depend on the host compiler's default `-march`**. On
  Ubuntu 26.04 GCC defaults to `x86-64-v3` (AVX2); QEMU's default `qemu64`
  CPU model rejects the resulting 256-bit AVX moves with `#GP`, which becomes
  a triple fault because the kernel IDT is not loaded yet during early boot.
  The Makefile pins `-march=x86-64 -mno-avx -mno-avx2` (plus `-mno-sse`,
  `-mno-mmx`, `-mno-80387`); keep those flags when adding new compiler
  options or toolchain files.
- The workflow prints toolchain versions and, on failure, re-runs QEMU with
  `-d int,cpu_reset,guest_errors -D /tmp/qemu.log` and greps/tails the log
  (look for `check_exception`, `v=`, `Triple fault`), so a red run usually
  explains itself in the job log.
- `scripts/test.py` waits for the final `The system has been halted` line
  after `panic`/`fault`; waiting only for `KERNEL PANIC` is racy because the
  serial output arrives in several chunks.
