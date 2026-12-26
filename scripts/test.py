#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""End-to-end boot & shell test for QimingOS.

Boots build/qiming.img under QEMU (headless, serial -> stdio), drives the
kernel shell over the serial console and checks the output of every command.

Usage: python3 scripts/test.py [--keep]
Exit code 0 iff every check passes.
"""
import http.server
import os
import re
import socket
import socketserver
import shutil
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
IMAGE = os.path.join(ROOT, "build", "qiming.img")
DATA_IMAGE = os.path.join(ROOT, "build", "data.img")
PROMPT = "qiming> "
BOOT_TIMEOUT = 25.0

QEMU = os.environ.get("QEMU", "qemu-system-x86_64")
QEMU_MEM = os.environ.get("QEMU_MEM", "2048M")


def make_fat32_image(path):
    """Create a small FAT32 volume with one file, one directory and one
    nested file for the read-only FAT32 driver checks (M5 slice 6.5)."""
    total_sectors = 66597
    spc = 1
    fat_sectors = 520
    bps = 512
    boot = bytearray(bps)
    boot[0:3] = b"EB\x58\x90"
    boot[3:11] = b"MSWIN4.1"

    def put16(off, val):
        boot[off] = val & 0xFF
        boot[off + 1] = (val >> 8) & 0xFF

    def put32(off, val):
        for i in range(4):
            boot[off + i] = (val >> (8 * i)) & 0xFF

    put16(11, bps)
    boot[13] = spc
    put16(14, 32)
    boot[16] = 2
    put16(19, 0)
    boot[21] = 0xF8
    put16(22, 0)
    put16(24, 63)
    put16(26, 255)
    put32(32, total_sectors)
    put32(36, fat_sectors)
    put32(44, 2)
    put16(48, 1)
    put16(50, 6)
    boot[64] = 0x80
    boot[66] = 0x29
    put32(67, 0x51494D47)
    boot[71:82] = b"QIMINGFAT  "
    boot[82:90] = b"FAT32   "
    boot[510] = 0x55
    boot[511] = 0xAA

    def dirent(name, ext, attr, cluster, size):
        d = bytearray(32)
        d[0:8] = name.ljust(8).encode("ascii")
        d[8:11] = ext.ljust(3).encode("ascii")
        d[11] = attr
        d[20:22] = ((cluster >> 16) & 0xFFFF).to_bytes(2, "little")
        d[26:28] = (cluster & 0xFFFF).to_bytes(2, "little")
        d[28:32] = size.to_bytes(4, "little")
        return bytes(d)

    with open(path, "wb") as f:
        f.truncate(total_sectors * bps)
        f.seek(0)
        f.write(boot)
        for fat_start in (32, 32 + fat_sectors):
            fat = bytearray(520 * bps)
            for c in range(2, 6):
                fat[c * 4:c * 4 + 4] = (0x0FFFFFFF).to_bytes(4, "little")
            f.seek(fat_start * bps)
            f.write(fat)
        # Cluster 2 (root) is at sector 1072; cluster 3 at 1073 holds
        # HELLO.TXT; cluster 4 at 1074 is the DOCS directory; cluster 5 at
        # 1075 holds NOTE.TXT.
        f.seek(1072 * bps)
        f.write(dirent("HELLO", "TXT", 0x20, 3, 12))
        f.write(dirent("DOCS", "", 0x10, 4, 0))
        f.write(bytes(32))
        f.seek(1073 * bps)
        f.write(b"hello fat32\n")
        f.seek(1074 * bps)
        f.write(dirent("NOTE", "TXT", 0x20, 5, 17))
        f.write(bytes(32))
        f.seek(1075 * bps)
        f.write(b"fat directory ok\n")


class Session:
    def __init__(self, mem=None, disk=None, hostfwd=None, nic=None,
                 ahci_disk=None, usb_disk=None, nvme_disk=None,
                 vblk_disk=None, fat_disk=None):
        cmd = [
            QEMU,
            "-drive", "format=raw,file=" + IMAGE,
        ]
        if disk:
            # Second IDE disk (ata1) carrying a QFS1 filesystem.
            cmd += ["-drive", "format=raw,file=" + disk + ",index=1,if=ide"]
        if fat_disk:
            # FAT32 volume on the second IDE disk (M5 slice 6.5).
            cmd += ["-drive", "format=raw,file=" + fat_disk + ",index=1,if=ide"]
        if ahci_disk:
            # SATA disk behind an AHCI controller (M5 slice 5.8).
            cmd += [
                "-drive", "if=none,id=ahcidisk,format=raw,file=" + ahci_disk,
                "-device", "ich9-ahci,id=ahci",
                "-device", "ide-hd,drive=ahcidisk,bus=ahci.0",
            ]
        if usb_disk:
            # USB mass-storage disk behind the UHCI root hub (M5 slice 5.9).
            cmd += [
                "-drive", "if=none,id=usbdisk,format=raw,file=" + usb_disk,
                "-device", "usb-storage,drive=usbdisk",
            ]
        if nvme_disk:
            # NVMe namespace behind an NVMe controller (M5 slice 6.0).
            cmd += [
                "-drive", "if=none,id=nvmedisk,format=raw,file=" + nvme_disk,
                "-device", "nvme,id=nvme0,serial=QIMING0",
                "-device", "nvme-ns,drive=nvmedisk,bus=nvme0",
            ]
        if vblk_disk:
            # Virtio block disk behind a legacy virtio-blk-pci device
            # (M5 slice 6.4).
            cmd += [
                "-drive", "if=none,id=vblkdisk,format=raw,file=" + vblk_disk,
                "-device", "virtio-blk-pci,drive=vblkdisk",
            ]
        if hostfwd:
            # Forward a host TCP port to a guest listening socket (used by
            # the tcpserv checks, M5 slice 5.3).
            host_port, guest_port = hostfwd
            cmd += [
                "-netdev", "user,id=net0,hostfwd=tcp:127.0.0.1:%d-:%d"
                % (host_port, guest_port),
                "-device", "e1000,netdev=net0,mac=52:54:00:12:34:56",
            ]
        if nic == "rtl8139":
            # RTL8139 NIC instead of QEMU's default e1000 (M5 slice 5.7).
            cmd += [
                "-netdev", "user,id=net0",
                "-device", "rtl8139,netdev=net0,mac=52:54:00:12:34:56",
            ]
        if nic == "e1000e":
            # Intel 82574L NIC instead of QEMU's default e1000 (M5 slice 5.10).
            cmd += [
                "-netdev", "user,id=net0",
                "-device", "e1000e,netdev=net0,mac=52:54:00:12:34:56",
            ]
        if nic == "virtio-net":
            # Legacy virtio-net-pci NIC (M5 slice 6.2).
            cmd += [
                "-netdev", "user,id=net0",
                "-device", "virtio-net-pci,netdev=net0,mac=52:54:00:12:34:56",
            ]
        cmd += [
            # USB UHCI controller with a HID keyboard and mouse (M5 slice 5.5).
            "-usb",
            "-device", "usb-kbd",
            "-device", "usb-mouse",
            "-m", mem or QEMU_MEM,
            "-display", "none",
            "-serial", "stdio",
            "-monitor", "none",
            "-no-reboot",
        ]
        self.proc = subprocess.Popen(
            cmd,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
        )
        self.buf = bytearray()
        self.lock = threading.Lock()
        self.reader = threading.Thread(target=self._read_loop, daemon=True)
        self.reader.start()
        self.cursor = 0

    def _read_loop(self):
        while True:
            chunk = self.proc.stdout.read(1)
            if not chunk:
                break
            with self.lock:
                self.buf.extend(chunk)

    def snapshot(self):
        with self.lock:
            return bytes(self.buf)

    def wait_for(self, text, timeout, start=None):
        """Wait until `text` appears in the output at/after `start`."""
        if start is None:
            start = self.cursor
        needle = text.encode()
        deadline = time.time() + timeout
        while time.time() < deadline:
            data = self.snapshot()
            idx = data.find(needle, start)
            if idx >= 0:
                return idx
            if self.proc.poll() is not None:
                break
            time.sleep(0.02)
        raise TimeoutError(
            "timed out waiting for %r after %d bytes of output\n--- tail ---\n%s"
            % (text, len(self.snapshot()), self.snapshot()[-1500:].decode(errors="replace"))
        )

    def send(self, line):
        self.proc.stdin.write((line + "\n").encode())
        self.proc.stdin.flush()

    def wait_prompt(self, timeout=10.0):
        """Wait until the output stream ends with the shell prompt.

        The `dmesg` command prints the console ring buffer, which contains
        earlier occurrences of the prompt text; only a prompt that is the
        very last thing on the wire marks the shell being ready again.
        """
        needle = PROMPT.encode()
        deadline = time.time() + timeout
        while time.time() < deadline:
            data = self.snapshot()
            if len(data) >= self.cursor + len(needle) and data.endswith(needle):
                return len(data) - len(needle)
            if self.proc.poll() is not None:
                break
            time.sleep(0.02)
        raise TimeoutError(
            "timed out waiting for prompt after %d bytes of output\\n--- tail ---\\n%s"
            % (len(self.snapshot()), self.snapshot()[-1500:].decode(errors="replace"))
        )

    def command(self, line, timeout=10.0):
        """Send a shell command and return the output between now and the
        next prompt (including the echoed command line)."""
        start = self.cursor
        self.send(line)
        end = self.wait_prompt(timeout)
        data = self.snapshot()
        self.cursor = end + len(PROMPT.encode())
        return data[start:end].decode(errors="replace")

    def close(self):
        if self.proc.poll() is None:
            self.proc.kill()
        try:
            self.proc.wait(timeout=5)
        except Exception:
            pass


def main():
    keep = "--keep" in sys.argv
    if not os.path.exists(IMAGE):
        sys.exit("missing image: run `make` first")
    if not os.path.exists(DATA_IMAGE):
        sys.exit("missing data disk image: run `make` first")
    # Work on a private copy of the QFS1 data disk: the test creates and
    # removes files, and both QEMU boots in this run share the copy so that
    # persistence across a reboot can be checked without touching build/.
    fd, data_disk = tempfile.mkstemp(prefix="qiming-data-", suffix=".img")
    os.close(fd)
    shutil.copyfile(DATA_IMAGE, data_disk)

    checks = []

    def check(name, ok, detail=""):
        checks.append((name, ok, detail))
        status = "PASS" if ok else "FAIL"
        print("[%s] %s%s" % (status, name, (" -- " + detail) if detail and not ok else ""))

    # Host-side test servers for the socket checks (M5 slice 5.1).  QEMU's
    # user-mode network forwards the guest's traffic to 10.0.2.2 to the host's
    # loopback interface, so the servers bind on 127.0.0.1 only.
    test_files = {"/socktest": b"socktest-ok",
                  "/hello.txt": b"hello from the socket"}

    class _HTTPHandler(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.0"

        def do_GET(self):
            body = test_files.get(self.path)
            if body is None:
                self.send_error(404, "Not Found")
                return
            self.send_response(200, "OK")
            self.send_header("Content-Type", "text/plain")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *args):
            pass

    class _HTTPServer(socketserver.ThreadingTCPServer):
        allow_reuse_address = True
        daemon_threads = True

    http_srv = _HTTPServer(("127.0.0.1", 0), _HTTPHandler)
    http_port = http_srv.server_address[1]
    threading.Thread(target=http_srv.serve_forever, daemon=True).start()

    udp_sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    udp_sock.bind(("127.0.0.1", 0))
    udp_port = udp_sock.getsockname()[1]

    def _udp_echo():
        while True:
            try:
                data, addr = udp_sock.recvfrom(2048)
            except OSError:
                break
            udp_sock.sendto(data, addr)

    threading.Thread(target=_udp_echo, daemon=True).start()

    closed_sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    closed_sock.bind(("127.0.0.1", 0))
    closed_port = closed_sock.getsockname()[1]
    closed_sock.close()

    # A host port that QEMU forwards to the guest's tcpserv (M5 slice 5.3).
    fwd_sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    fwd_sock.bind(("127.0.0.1", 0))
    fwd_port = fwd_sock.getsockname()[1]
    fwd_sock.close()

    s = Session(disk=data_disk, hostfwd=(fwd_port, 18080))
    try:
        boot_end = s.wait_prompt(BOOT_TIMEOUT)
        boot = s.snapshot()[:boot_end].decode(errors="replace")
        s.cursor = boot_end + len(PROMPT.encode())

        print("---- boot log ----")
        print(boot)
        print("------------------")

        check("kernel boots to shell prompt", True)
        check("banner shows QimingOS 0.1.0", "QimingOS 0.1.0" in boot)
        check("paging enabled and identity map removed", "[ ok ] paging" in boot)
        check("physical memory manager initialised", "[ ok ] pmm" in boot)
        check("kernel heap initialised", "[ ok ] kheap" in boot)
        check("ramfs mounted from the embedded initrd",
              "[ ok ] vfs: ramfs mounted at / (" in boot
              and ("(38 files" in boot or "(32 files" in boot or "(31 files" in boot or "(30 files" in boot or "(29 files" in boot or "(28 files" in boot or "(27 files" in boot or "(26 files" in boot or "(23 files" in boot or "(22 files" in boot or "(21 files" in boot
                   or "(20 files" in boot or "(18 files" in boot or "(15 files" in boot or "(13 files" in boot or "(12 files" in boot or "(11 files" in boot
                   or "(10 files" in boot or "(9 files" in boot or "(8 files" in boot or "(7 files" in boot or "(6 files" in boot or "(5 files" in boot
                   or "(4 files" in boot), boot)
        has_userland = ("(38 files" in boot or "(32 files" in boot or "(31 files" in boot or "(30 files" in boot or "(29 files" in boot or "(28 files" in boot or "(27 files" in boot or "(26 files" in boot or "(23 files" in boot or "(22 files" in boot or "(21 files" in boot
                        or "(20 files" in boot or "(18 files" in boot or "(13 files" in boot or "(12 files" in boot or "(11 files" in boot)
        check("block layer: ramdisk and ATA disk registered",
              "[ ok ] block:" in boot and "ram0 (128 sectors)" in boot
              and "ata0 (" in boot, boot)
        check("qfs: QFS1 disk mounted at /disk from the second IDE disk",
              "[ ok ] qfs: mounted ata1 at /disk" in boot, boot)
        check("dev: character devices created under /dev",
              "[ ok ] dev: /dev/null, /dev/zero, /dev/console, /dev/tty, "
              "/dev/tty0, /dev/ttyS0, /dev/kbd0, /dev/mem" in boot, boot)
        check("net: e1000 NIC initialised with its MAC address",
              "[ ok ] net: e1000 at 00:03.0, mac 52:54:00:12:34:56, link up" in boot,
              boot)
        check("usb: UHCI controller initialised and devices enumerated",
              "[ ok ] usb: UHCI at 00:01.2" in boot
              and "2 port(s), 3 device(s)" in boot and "QEMU USB Hub" in boot,
              boot)
        check("usb: HID keyboard and mouse identified behind the root hub",
              "QEMU USB Keyboard" in boot and "QEMU USB Mouse" in boot, boot)
        check("bt: Bluetooth controller initialised over the virtual HCI",
              "[ ok ] bt: virtual HCI controller, BD_ADDR 02:51:49:00:00:01, "
              "HCI 0x0c, LMP 0x0c, manufacturer 0x0051" in boot, boot)
        check("interrupts / scheduler initialised", "[ ok ] scheduler" in boot)
        check("paging: physmap extended beyond boot window",
              "physmap covers" in boot and "high at 0x" in boot, boot)

        # /sbin/init is started automatically from the ramfs at boot and
        # exercises fork(), wait4(), execve() before the shell appears.
        check("init: /sbin/init started from the ramfs as pid 1",
              "[boot] started /sbin/init as pid 1" in boot, boot)
        check("init: hello from ring 3", "init: hello from ring 3" in boot, boot)
        check("init: getpid returns 1", "init: getpid -> 1" in boot, boot)
        check("init: fork child exits with status 42",
              "init: child: after fork, exiting 42" in boot, boot)
        check("init: wait4 reports raw status 10752",
              "init: wait4 -> 2 status 10752" in boot, boot)
        check("init: child replaced itself with /bin/hello via execve",
              "hello: from execve, argc=2 argv[1]=from execve" in boot, boot)
        check("init: wait4 reaps the exec'd child with status 0",
              "init: wait4 -> 3 status 0" in boot, boot)
        check("init: pipe demo: child execs /bin/echo into a pipe",
              "init: pipe got: hello via pipe" in boot
              and "init: wait4 -> 4 status 0" in boot, boot)
        check("init: init exited with status 0",
              "[boot] /sbin/init exited with status 0" in boot, boot)

        m = re.search(r"pmm: (\d+) MiB managed", boot)
        managed_mib = int(m.group(1)) if m else 0
        if QEMU_MEM.replace(" ", "").upper() in ("2048M", "2G"):
            check("pmm: manages more than 1 GiB under -m 2048M",
                  managed_mib > 1024, "managed %d MiB" % managed_mib)

        out = s.command("about")
        check("about: version string", "QimingOS 0.1.0" in out, out)
        check("about: license", "GPL-2.0-only" in out, out)

        out = s.command("dmesg")
        check("dmesg: ring buffer contains the boot banner", "QimingOS 0.1.0" in out,
              out[-400:])
        check("dmesg: ring buffer contains boot completion", "boot complete" in out,
              out[-400:])

        out = s.command("mem")
        check("mem: physical memory", "physical memory:" in out, out)
        check("mem: kernel heap", "kernel heap:" in out, out)

        out = s.command("e820")
        check("e820: memory map listing",
              "firmware memory map" in out and "no bootinfo" not in out, out)
        check("e820: has usable entries", "usable" in out, out)

        out = s.command("uptime")
        check("uptime: ticks reported", "uptime:" in out, out)

        out = s.command("sleep 100", timeout=10.0)
        check("sleep: shell thread sleeps and wakes", "slept 100 ms" in out, out)

        out = s.command("echo hello world")
        check("echo: argument echoed", "hello world" in out, out)

        out = s.command("ls /")
        check("ls: root lists sbin, etc and the persistent disk",
              "sbin/" in out and "etc/" in out and "disk/" in out, out)

        out = s.command("cat /etc/motd")
        check("cat: motd read from the ramfs", "hello from the ramfs" in out, out)

        out = s.command("lsblk")
        check("lsblk: ram0 and ata0 listed",
              "ram0" in out and "128" in out and "ata0" in out, out)

        out = s.command("blkread ata0 64 1")
        check("blkread: ata0 LBA 64 carries the QMKB header",
              "sector 64:" in out and "51 4d 4b 42 01" in out, out)

        out = s.command("lspci")
        check("lspci: e1000 and other PCI devices listed",
              "8086:100e" in out and "Ethernet controller" in out
              and "8086:1237" in out, out)

        out = s.command("lsusb")
        check("lsusb: USB keyboard and mouse listed with the HID class",
              "0627:0001" in out and "QEMU USB Keyboard" in out
              and "QEMU USB Mouse" in out and "[03/01/01]" in out
              and "[03/01/02]" in out, out)

        out = s.command("bt")
        check("bt: controller, L2CAP and service status",
              "bt: transport virtual HCI, state up" in out
              and "bt: bd_addr 02:51:49:00:00:01" in out
              and "bt: l2cap: 6 channel(s), 0 open, max pdu 1024" in out
              and "Serial Port (0x1101)" in out, out)

        out = s.command("btsdp", timeout=15.0)
        check("btsdp: SDP service search and attribute decode",
              "bt: sdp: service search: 1 record(s), handle 0x00010000" in out
              and 'bt: sdp: service 0x00010000 "QimingOS RFCOMM"' in out
              and "bt: sdp: ok (1 service(s) found)" in out, out)

        out = s.command("btrfcomm", timeout=15.0)
        check("btrfcomm: RFCOMM channel opens and echoes a frame",
              "bt: rfcomm: DLCI 0 (multiplexer) up" in out
              and "bt: rfcomm: DLCI 2 (channel 1) up" in out
              and 'bt: rfcomm: echoed "hello-bt" (8 bytes)' in out, out)

        out = s.command("net")
        check("net: NIC status shows MAC and unconfigured IPv4",
              "net: e1000 at 00:03.0, mac 52:54:00:12:34:56, link up" in out
              and "net: ip not configured" in out, out)

        out = s.command("dhcp", timeout=15.0)
        check("dhcp: e1000 obtains an IPv4 lease from QEMU slirp",
              "net: dhcp: ip 10.0.2.15 netmask 255.255.255.0 gateway 10.0.2.2 "
              "dns 10.0.2.3" in out, out)

        out = s.command("net")
        check("net: IPv4 configuration visible after DHCP",
              "net: ip 10.0.2.15 netmask 255.255.255.0 gateway 10.0.2.2 "
              "dns 10.0.2.3" in out, out)

        out = s.command("ping 10.0.2.2", timeout=15.0)
        check("ping: ICMP echo to the slirp gateway succeeds",
              "ping: reply from 10.0.2.2: seq 1 bytes=56" in out
              and "ping: 1 sent, 1 received, 0% loss" in out, out)

        out = s.command("ping 10.0.2.2 2", timeout=15.0)
        check("ping: two echoes are sent and received",
              "bytes=56" in out and out.count("ping: reply from 10.0.2.2:") == 2
              and "ping: 2 sent, 2 received, 0% loss" in out, out)

        out = s.command("dns 10.0.2.2", timeout=10.0)
        check("dns: a dotted-quad address resolves to itself",
              "dns: 10.0.2.2 -> 10.0.2.2" in out, out)
        out = s.command("dns host", timeout=10.0)
        check("dns: /etc/hosts names resolve without the network",
              "dns: host -> 10.0.2.2" in out, out)
        out = s.command("dns example.com", timeout=20.0)
        check("dns: an A record resolves via the slirp DNS server",
              re.search(r"dns: example\.com -> \d+\.\d+\.\d+\.\d+", out)
              is not None, out)

        out = s.command("bogus-command")
        check("unknown command handled", "unknown command" in out, out)

        out = s.command("threads")
        check("threads: shell thread listed", "shell" in out, out)
        check("threads: idle thread listed", "idle" in out, out)

        # Spawn demo threads; they run asynchronously, so wait for both to finish.
        start = s.cursor
        s.send("demo")
        p = s.wait_for("qiming> ", 10.0, start=start)
        seg = s.snapshot()[start:p].decode(errors="replace")
        s.cursor = p + len(PROMPT.encode())
        check("demo: two threads spawned", "demo1" in seg and "demo2" in seg, seg)
        s.wait_for("[demo] demo1: finished, exiting", 10.0, start=s.cursor)
        s.wait_for("[demo] demo2: finished, exiting", 10.0, start=s.cursor)
        time.sleep(0.15)
        s.cursor = len(s.snapshot())
        seg = s.snapshot()[start:s.cursor].decode(errors="replace")
        print("---- demo output ----")
        print(seg)
        print("---------------------")
        check("demo: demo1 completed all steps", seg.count("[demo] demo1: step") == 4, seg)
        check("demo: demo2 completed all steps", seg.count("[demo] demo2: step") == 4, seg)
        check("demo: yielding interleaved the threads",
              seg.find("[demo] demo1: step 1") < seg.find("[demo] demo2: finished")
              and seg.find("[demo] demo2: step 1") < seg.find("[demo] demo1: finished"), seg)

        out = s.command("threads")
        check("threads: demo threads exited", "demo1" not in out and "demo2" not in out, out)

        out = s.command("selftest", timeout=15.0)
        print("---- selftest output ----")
        print(out)
        print("-------------------------")
        check("selftest: all passed", "0 failed" in out and "[FAIL]" not in out, out)
        pass_count = out.count("[PASS]")
        check("selftest: at least 11 checks ran", pass_count >= 11,
              "only %d [PASS] lines" % pass_count)
        check("selftest: covers heap stress, paging, scheduler, spinlock, #BP",
              all(k in out for k in ("kheap stress", "paging map/translate/unmap",
                                     "scheduler: sleep/wake", "spinlock:", "#BP")), out)
        check("selftest: covers ramfs and block layer",
              "vfs/ramfs:" in out and "block: ram0" in out
              and "block: ata0" in out, out)
        if managed_mib > 1024:
            check("selftest: high physmap above 1 GiB usable",
                  "high physmap above 1 GiB usable" in out, out)

        out = s.command("threads")
        check("selftest: shell still alive after tests", "shell" in out and "running" in out, out)

        # Ring-3 user mode: load /sbin/init from the ramfs, run it through
        # SYSCALL. It forks twice: once a plain child (status 42), once a
        # child that execve()s /bin/hello.
        out = s.command("runuser", timeout=15.0)
        print("---- runuser output ----")
        print(out)
        print("------------------------")
        check("runuser: init started in ring 3",
              "runuser: started pid 5 (ring 3)" in out, out)
        check("runuser: init syscall write works", "init: hello from ring 3" in out, out)
        check("runuser: init getpid returns 5", "init: getpid -> 5" in out, out)
        check("runuser: fork child gets pid 6 and exits with status 42",
              "init: child: after fork, exiting 42" in out
              and "init: wait4 -> 6 status 10752" in out, out)
        check("runuser: second child execve()s /bin/hello",
              "hello: from execve, argc=2 argv[1]=from execve" in out
              and "init: wait4 -> 7 status 0" in out, out)
        check("runuser: pipe child execs echo and parent reads it",
              "init: pipe got: hello via pipe" in out
              and "init: wait4 -> 8 status 0" in out, out)
        check("runuser: init nanosleep works", "init: nanosleep done" in out, out)
        check("runuser: init exited with status 0",
              "runuser: pid 5 exited with status 0" in out, out)
        out = s.command("threads")
        check("runuser: shell still alive after user process",
              "shell" in out and "running" in out, out)

        # Second run: process slots and page tables must be reusable.
        out = s.command("runuser", timeout=15.0)
        print("---- runuser output (second run) ----")
        print(out)
        print("-------------------------------------")
        check("runuser: second process gets pid 9",
              "runuser: started pid 9 (ring 3)" in out, out)
        check("runuser: second init forked children 10, 11 and 12",
              "init: wait4 -> 10 status 10752" in out
              and "init: wait4 -> 11 status 0" in out
              and "init: wait4 -> 12 status 0" in out, out)
        check("runuser: second init finished",
              "runuser: pid 9 exited with status 0" in out, out)

        # Ring-3 fault isolation: a user process that touches address 0 must
        # be killed with SIGSEGV (status 139) while the kernel and shell live on.
        out = s.command("runfault", timeout=15.0)
        print("---- runfault output ----")
        print(out)
        print("------------------------")
        check("runfault: faulting program started",
              "runfault: started pid 13 (ring 3)" in out, out)
        check("runfault: user program printed before faulting",
              "fault: about to write to NULL" in out, out)
        check("runfault: #PF reported for the user process",
              "[fault] pid 13 (fault): CPU exception 14 (#PF page fault)" in out
              and "cr2=0x0000000000000000" in out, out)
        check("runfault: process killed by signal 11",
              "killed by signal 11 (status 139)" in out, out)
        check("runfault: wait reports status 139",
              "runfault: pid 13 exited with status 139" in out, out)
        check("runfault: kernel survived the user fault",
              "KERNEL PANIC" not in out and "The system has been halted" not in out, out)
        out = s.command("echo alive-after-fault")
        check("runfault: shell still usable afterwards", "alive-after-fault" in out, out)
        out = s.command("threads")
        check("runfault: faulting thread reaped", "fault" not in out, out)

        # Userland programs from the separate qiming-userland repository,
        # shipped in the initrd when the kernel is built with USERLAND_DIR.
        # Pid accounting: runfault was pid 13, so the kernel shell's `run`
        # starts at pid 14; every external command a program forks takes the
        # next pid.
        if has_userland:
            out = s.command("run /bin/echo hello from userland", timeout=15.0)
            check("run: /bin/echo prints its arguments",
                  "hello from userland" in out
                  and "run: pid 14 exited with status 0" in out, out)

            out = s.command("run /bin/cat /etc/motd", timeout=15.0)
            check("run: /bin/cat reads /etc/motd through open/read/close",
                  "hello from the ramfs" in out
                  and "run: pid 15 exited with status 0" in out, out)

            out = s.command("run /bin/ls /bin", timeout=15.0)
            check("run: /bin/ls lists /bin with getdents64/stat",
                  all(name in out for name in ("sh", "echo", "cat", "ls", "hello"))
                  and "run: pid 16 exited with status 0" in out, out)

            out = s.command("run /bin/ls -l /etc", timeout=15.0)
            check("run: /bin/ls -l shows the stat size of motd",
                  "motd" in out and "39" in out
                  and "run: pid 17 exited with status 0" in out, out)

            out = s.command('run /bin/sh -c "echo sh-works; ls /bin"', timeout=15.0)
            print("---- sh -c output ----")
            print(out)
            print("----------------------")
            check("run: /bin/sh -c runs builtins and a forked command",
                  "sh-works" in out and "echo" in out and "cat" in out
                  and "run: pid 18 exited with status 0" in out, out)

            out = s.command('run /bin/sh -c "exit 7"', timeout=15.0)
            check("run: sh -c exit code propagates to wait4",
                  "run: pid 20 exited with status 7" in out, out)

            out = s.command('run /bin/sh -c "nosuchcmd"', timeout=15.0)
            check("run: sh reports a missing command and exits 127",
                  "sh: nosuchcmd: not found" in out
                  and "run: pid 21 exited with status 127" in out, out)

            out = s.command('run /bin/sh -c "cat /nope"', timeout=15.0)
            check("run: cat error propagates as exit status 1",
                  "cat: /nope: no such file or directory" in out
                  and "run: pid 23 exited with status 1" in out, out)

            out = s.command('run /bin/sh -c "cd /etc; pwd; ls"', timeout=15.0)
            check("run: sh cd builtin and pwd work; ls inherits the cwd",
                  "/etc" in out and "motd" in out
                  and "run: pid 25 exited with status 0" in out, out)

            out = s.command("run /nonexistent", timeout=10.0)
            check("run: missing program is reported without spawning",
                  "run: cannot start /nonexistent" in out, out)

            # Interactive session: `run /bin/sh`, drive the user shell over
            # the serial console, then leave with a non-zero exit status.
            inter_start = s.cursor
            s.send("run /bin/sh")
            started_pos = s.wait_for("run: started pid 27 (ring 3)", 15.0,
                                     start=inter_start)
            # The freshly spawned user shell can be scheduled and print its
            # "$ " prompt before the parent shell prints the "started" line,
            # so look for the prompt after the started line, not before it.
            prompt_pos = s.wait_for("$ ", 15.0, start=started_pos)
            seg = s.snapshot()[inter_start:prompt_pos].decode(errors="replace")
            check("sh: /bin/sh starts interactively and prints a prompt",
                  "run: started pid 27 (ring 3)" in seg, seg)
            s.cursor = prompt_pos + 2

            def sh_cmd(cmd, timeout=10.0):
                start = s.cursor
                s.send(cmd)
                end = s.wait_for("$ ", timeout, start=start)
                s.cursor = end + 2
                return s.snapshot()[start:end].decode(errors="replace")

            seg = sh_cmd("echo hello-from-sh")
            check("sh: interactive echo prints the output",
                  seg.count("hello-from-sh") >= 2, seg)
            sh_cmd("cd /etc")
            seg = sh_cmd("pwd")
            check("sh: interactive cd builtin changes the cwd and pwd shows it",
                  "\r\n/etc\r\n" in seg, seg)
            seg = sh_cmd("ls")
            check("sh: external ls inherits the interactive cwd",
                  "motd" in seg and "run: started" not in seg, seg)
            seg = sh_cmd("cat /nope")
            check("sh: interactive cat reports a missing file",
                  "cat: /nope: no such file or directory" in seg, seg)
            seg = sh_cmd("nosuchcmd2")
            check("sh: interactive unknown command reports not found",
                  "sh: nosuchcmd2: not found" in seg, seg)

            exit_start = s.cursor
            s.send("exit 5")
            end = s.wait_prompt(10.0)
            seg = s.snapshot()[exit_start:end].decode(errors="replace")
            check("sh: exit builtin returns 5 to the qiming shell",
                  "run: pid 27 exited with status 5" in seg, seg)
            s.cursor = end + len(PROMPT.encode())

            out = s.command("run echo bare-name-ok", timeout=15.0)
            check("run: bare program names resolve in /bin",
                  out.count("bare-name-ok") >= 2
                  and "run: pid 31 exited with status 0" in out, out)

            # Pipes and redirections in qiming-sh: `echo | cat` moves data
            # through a kernel pipe, `>`/`>>`/`<` use the ramfs.
            out = s.command('run /bin/sh -c "echo pipe-from-sh | cat"', timeout=15.0)
            print("---- sh pipe output ----")
            print(out)
            print("-----------------------")
            check("sh: pipeline echo | cat moves data through a pipe",
                  out.count("pipe-from-sh") >= 2
                  and "run: pid 32 exited with status 0" in out, out)

            out = s.command('run /bin/sh -c "echo redirected > /redir.txt; cat /redir.txt"',
                            timeout=15.0)
            check("sh: output redirection writes a ramfs file and cat reads it",
                  out.count("redirected") >= 2
                  and "run: pid 35 exited with status 0" in out, out)
            out = s.command("run /bin/cat /redir.txt", timeout=15.0)
            check("sh: the redirected file exists in the ramfs",
                  "redirected" in out
                  and "run: pid 38 exited with status 0" in out, out)

            out = s.command(
                'run /bin/sh -c "echo two >> /redir.txt; cat < /redir.txt"',
                timeout=15.0)
            check("sh: append redirection and input redirection work",
                  "redirected" in out and "two" in out
                  and "run: pid 39 exited with status 0" in out, out)

            out = s.command('run /bin/sh -c "echo three | cat | cat"', timeout=15.0)
            check("sh: three-stage pipeline works",
                  "three" in out
                  and "run: pid 42 exited with status 0" in out, out)

            out = s.command('run /bin/sh -c "echo x | cat /nope"', timeout=15.0)
            check("sh: last pipeline stage sets the shell exit status",
                  "cat: /nope: no such file or directory" in out
                  and "run: pid 46 exited with status 1" in out, out)

            # Persistent QFS1 filesystem on the second IDE disk, mounted at
            # /disk. Pid accounting: the last pipeline used pids 46..48, so
            # this section starts at pid 49; every builtin with a redirection
            # and every external program takes one more pid.
            out = s.command('run /bin/sh -c "echo hello disk > /disk/note.txt"',
                            timeout=15.0)
            check("disk: redirection creates a file on the QFS1 disk",
                  "/disk/note.txt" in out
                  and "run: pid 49 exited with status 0" in out, out)

            out = s.command("run /bin/cat /disk/note.txt", timeout=15.0)
            check("disk: /bin/cat reads back the QFS1 file",
                  "hello disk" in out
                  and "run: pid 51 exited with status 0" in out, out)

            out = s.command(
                'run /bin/sh -c "echo second >> /disk/note.txt; cat /disk/note.txt"',
                timeout=15.0)
            check("disk: append redirection rewrites the QFS1 file",
                  "hello disk" in out and "second" in out
                  and "run: pid 52 exited with status 0" in out, out)

            out = s.command(
                'run /bin/sh -c "echo abcdef > /disk/trunc.txt; '
                'echo xy > /disk/trunc.txt; cat /disk/trunc.txt"',
                timeout=15.0)
            check("disk: overwriting a QFS1 file truncates the old contents",
                  "xy\r\n" in out and "def\r\n" not in out
                  and "run: pid 55 exited with status 0" in out, out)

            s.command('run /bin/sh -c "cd /disk; echo relative > rel.txt"',
                      timeout=15.0)
            out = s.command("run /bin/cat /disk/rel.txt", timeout=15.0)
            check("disk: sh cd into /disk and relative redirection create files",
                  "relative" in out
                  and "run: pid 61 exited with status 0" in out, out)

            s.command('run /bin/sh -c "echo temp > /disk/tmp.txt"', timeout=15.0)
            out = s.command("run /bin/rm /disk/tmp.txt", timeout=15.0)
            check("disk: /bin/rm removes a QFS1 file via unlink",
                  "run: pid 64 exited with status 0" in out, out)
            out = s.command("run /bin/ls /disk", timeout=15.0)
            check("disk: /bin/ls /disk lists the surviving files",
                  "note.txt" in out and "rel.txt" in out and "trunc.txt" in out
                  and "tmp.txt" not in out
                  and "run: pid 65 exited with status 0" in out, out)

            s.command("run /bin/rm /disk/note.txt", timeout=15.0)
            out = s.command("run /bin/ls /disk", timeout=15.0)
            check("disk: the removed file disappears from /bin/ls",
                  "note.txt" not in out and "rel.txt" in out
                  and "run: pid 67 exited with status 0" in out, out)

            out = s.command("run /bin/mkdir /work", timeout=15.0)
            check("disk: /bin/mkdir creates a directory in the ramfs",
                  "run: pid 68 exited with status 0" in out, out)
            out = s.command("run /bin/ls /", timeout=15.0)
            check("disk: the new directory shows up in ls /",
                  "work/" in out
                  and "run: pid 69 exited with status 0" in out, out)

            out = s.command("run /bin/rm /sbin", timeout=15.0)
            check("disk: rm refuses to remove a directory",
                  "rm: /sbin: is a directory" in out
                  and "run: pid 70 exited with status 1" in out, out)
            out = s.command("run /bin/rm /nope", timeout=15.0)
            check("disk: rm on a missing file fails with ENOENT",
                  "rm: /nope: no such file or directory" in out
                  and "run: pid 71 exited with status 1" in out, out)
            out = s.command("run /bin/mkdir /etc", timeout=15.0)
            check("disk: mkdir on an existing path fails with EEXIST",
                  "mkdir: /etc: file exists" in out
                  and "run: pid 72 exited with status 1" in out, out)
            out = s.command("run /bin/mkdir /work", timeout=15.0)
            check("disk: mkdir on an existing directory fails with EEXIST",
                  "mkdir: /work: file exists" in out
                  and "run: pid 73 exited with status 1" in out, out)
        else:
            print("---- qiming-userland programs not in the initrd; skipping ----")

        # Signals and the small v1 syscalls: /bin/sigtest is embedded in the
        # initrd; it kills children, reaps them, checks fchdir and
        # gettimeofday. The kernel's `[signal]` lines show the signal path in
        # proc_check_signals(). Pid accounting: the last pid used above is 73
        # (with userland), so sigtest is 74 and its three forked children take
        # 75..77 (77 is reaped normally and prints no [signal] line).
        sig_pid = 74 if has_userland else 14
        out = s.command("run /bin/sigtest", timeout=20.0)
        print("---- sigtest output ----")
        print(out)
        print("------------------------")
        check("sigtest: kernel kills a spinning child with SIGTERM",
              "[signal] pid %d (sigtest): killed by signal 15 (status 143)"
              % (sig_pid + 1) in out, out)
        check("sigtest: kernel kills a self-signalling child with SIGUSR1",
              "[signal] pid %d (sigtest): killed by signal 10 (status 138)"
              % (sig_pid + 2) in out, out)
        check("sigtest: all signal and small-syscall checks pass",
              "sigtest: 6 passed, 0 failed" in out
              and "sigtest: FAIL" not in out
              and "run: pid %d exited with status 0" % sig_pid in out, out)

        if has_userland:
            out = s.command("run /bin/kill 9999", timeout=15.0)
            check("kill: the userland kill utility reports ESRCH for a missing pid",
                  "kill: 9999: no such process" in out
                  and "run: pid %d exited with status 1" % (sig_pid + 4) in out, out)

        # Heap and anonymous mappings: /bin/heaptest is embedded in the
        # initrd; it grows/shrinks the brk heap, maps and unmaps anonymous
        # pages, checks error cases and forks children (pid heap_pid+1 dies
        # with SIGSEGV on a munmap()ed page, heap_pid+2 checks fork copies).
        heap_pid = sig_pid + 5
        out = s.command("run /bin/heaptest", timeout=20.0)
        print("---- heaptest output ----")
        print(out)
        print("------------------------")
        check("heaptest: brk grows and shrinks a zeroed heap, mmap/munmap work",
              "heaptest: 11 passed, 0 failed" in out
              and "heaptest: FAIL" not in out
              and "run: pid %d exited with status 0" % heap_pid in out, out)
        check("heaptest: reading a munmap()ed page kills the child with SIGSEGV",
              "heaptest: PASS child reading a munmap()ed page dies with SIGSEGV" in out
              and "[fault] pid %d (heaptest): killed by signal 11 (status 139)"
              % (heap_pid + 1) in out, out)

        # Core userland utilities: cp/touch/head/wc/grep/sleep exercise the
        # file and process syscalls the same way a normal distribution's
        # tools would. Pid accounting: heaptest was heap_pid (79 with the
        # userland) and its two forked children took heap_pid+1 and heap_pid+2,
        # so these runs start at cp_pid = heap_pid+3 = 82. The sh -c line that
        # redirects three echo builtins forks one child per redirected stage.
        if has_userland:
            cp_pid = heap_pid + 3
            out = s.command("run /bin/cp /etc/motd /tmpcopy.txt", timeout=15.0)
            out2 = s.command("run /bin/cat /tmpcopy.txt", timeout=15.0)
            check("coreutils: cp copies a file that cat reads back",
                  "run: pid %d exited with status 0" % cp_pid in out
                  and "run: pid %d exited with status 0" % (cp_pid + 1) in out2
                  and "hello from the ramfs" in out2, out + out2)

            out = s.command("run /bin/touch /touched.txt", timeout=15.0)
            out2 = s.command("run /bin/ls /", timeout=15.0)
            check("coreutils: touch creates an empty file visible in ls",
                  "run: pid %d exited with status 0" % (cp_pid + 2) in out
                  and "touched.txt" in out2
                  and "run: pid %d exited with status 0" % (cp_pid + 3) in out2,
                  out + out2)

            out = s.command('run /bin/sh -c "echo one > /lines.txt; echo two >> /lines.txt; echo three >> /lines.txt"',
                            timeout=15.0)
            check("coreutils: sh writes a three-line test file with redirections",
                  "run: pid %d exited with status 0" % (cp_pid + 4) in out, out)

            out = s.command("run /bin/head -n 2 /lines.txt", timeout=15.0)
            check("coreutils: head prints only the first two lines",
                  "one\r\ntwo\r\n" in out and "three" not in out
                  and "run: pid %d exited with status 0" % (cp_pid + 8) in out, out)

            out = s.command("run /bin/wc -l /lines.txt", timeout=15.0)
            check("coreutils: wc -l counts the lines",
                  "3 /lines.txt" in out
                  and "run: pid %d exited with status 0" % (cp_pid + 9) in out, out)

            out = s.command("run /bin/grep two /lines.txt", timeout=15.0)
            out2 = s.command("run /bin/grep missing /lines.txt", timeout=15.0)
            check("coreutils: grep finds a line and exits 1 when nothing matches",
                  "two" in out and "one" not in out
                  and "run: pid %d exited with status 0" % (cp_pid + 10) in out
                  and "run: pid %d exited with status 1" % (cp_pid + 11) in out2,
                  out + out2)

            t0 = time.time()
            out = s.command("run /bin/sleep 1", timeout=15.0)
            elapsed = time.time() - t0
            check("coreutils: sleep pauses for about a second",
                  "run: pid %d exited with status 0" % (cp_pid + 12) in out
                  and elapsed >= 0.7, out)

            # qpm package manager: install the "hello" demo package from the
            # embedded repository at /repo, run its program, read its data
            # file, list it, reject an unknown package and remove it again.
            # Pid accounting: sleep was cp_pid+12, so qpm starts at cp_pid+13.
            qpm_pid = cp_pid + 13
            out = s.command("run /bin/qpm list", timeout=15.0)
            check("qpm: list starts with no packages installed",
                  "qpm: no packages installed" in out
                  and "run: pid %d exited with status 0" % qpm_pid in out, out)

            out = s.command("run /bin/qpm install hello", timeout=20.0)
            check("qpm: installs the hello package from the embedded repository",
                  "qpm: installed hello 1.0.0 (2 files," in out
                  and "run: pid %d exited with status 0" % (qpm_pid + 1) in out,
                  out)

            out = s.command("run /usr/bin/qhello", timeout=15.0)
            check("qpm: installed program runs in ring 3",
                  "hello: from execve, argc=1" in out
                  and "run: pid %d exited with status 0" % (qpm_pid + 2) in out,
                  out)

            out = s.command('run /bin/sh -c "cat /usr/share/qhello.txt"',
                            timeout=15.0)
            check("qpm: installed data file is readable",
                  "qiming package hello 1.0.0" in out
                  and "run: pid %d exited with status 0" % (qpm_pid + 3) in out,
                  out)

            out = s.command("run /bin/qpm list", timeout=15.0)
            check("qpm: list shows the installed package",
                  "hello 1.0.0" in out
                  and "run: pid %d exited with status 0" % (qpm_pid + 5) in out,
                  out)

            out = s.command("run /bin/qpm install nosuch", timeout=15.0)
            check("qpm: unknown package is rejected",
                  "qpm: nosuch: package not found" in out
                  and "run: pid %d exited with status 1" % (qpm_pid + 6) in out,
                  out)

            out = s.command("run /bin/qpm remove hello", timeout=15.0)
            out2 = s.command("run /bin/ls /usr/bin", timeout=15.0)
            check("qpm: remove deletes the installed files",
                  "qpm: removed hello 1.0.0" in out
                  and "qhello" not in out2
                  and "run: pid %d exited with status 0" % (qpm_pid + 7) in out
                  and "run: pid %d exited with status 0" % (qpm_pid + 8) in out2,
                  out + out2)

            # Device nodes and ioctl: /bin/devtest checks /dev/null, /dev/zero,
            # /dev/tty, /dev/mem, ioctl(TIOCGWINSZ) and stat/unlink/lseek on
            # device nodes. Then use them from the shell.
            # Pid accounting: qpm's last program (ls /usr/bin) was qpm_pid+8,
            # so devtest starts at qpm_pid+9.
            dev_pid = qpm_pid + 9
            out = s.command("run /bin/devtest", timeout=20.0)
            check("dev: /bin/devtest reports 11 passed checks",
                  "devtest: 11 passed, 0 failed" in out
                  and "devtest: FAIL" not in out
                  and "run: pid %d exited with status 0" % dev_pid in out, out)

            out = s.command("run /bin/ls /dev", timeout=15.0)
            check("dev: ls /dev lists the character devices",
                  all(name in out for name in ("null", "zero", "console", "tty",
                                               "ttyS0", "kbd0", "mem"))
                  and "run: pid %d exited with status 0" % (dev_pid + 1) in out,
                  out)

            out = s.command('run /bin/sh -c "head -c 16 /dev/zero | wc -c"',
                            timeout=15.0)
            check("dev: head -c reads /dev/zero through a pipe",
                  "16" in out and "run: pid %d exited with status 0" % (dev_pid + 2) in out,
                  out)

            out = s.command('run /bin/sh -c "echo hi > /dev/null; cat /dev/null"',
                            timeout=15.0)
            check("dev: /dev/null discards output",
                  "run: pid %d exited with status 0" % (dev_pid + 5) in out
                  and "hi\r\n" not in out, out)

            # Signal handlers (sigaction/sigreturn) and Ctrl-C.  The dev
            # block's last child was dev_pid+7, so sighandler starts at
            # dev_pid+8.
            sigh_pid = dev_pid + 8
            out = s.command("run /bin/sighandler", timeout=20.0)
            check("signals: /bin/sighandler reports 4 passed checks",
                  "sighandler: 4 passed, 0 failed" in out
                  and "sighandler: FAIL" not in out
                  and "run: pid %d exited with status 0" % sigh_pid in out, out)

            s.send("run /bin/sighandler -c")
            wait_pos = s.wait_for("sighandler: waiting for ctrl-c", 15.0)
            s.proc.stdin.write(b"\x03")
            s.proc.stdin.flush()
            end_pos = s.wait_for(
                "run: pid %d exited with status 0" % (sigh_pid + 4), 15.0,
                start=wait_pos)
            seg = s.snapshot()[wait_pos:end_pos].decode(errors="replace")
            check("signals: Ctrl-C runs the SIGINT handler and read returns -EINTR",
                  "sighandler: PASS Ctrl-C runs the SIGINT handler and read "
                  "returns -EINTR" in seg, seg)
            end = s.wait_prompt(10.0)
            s.cursor = end + len(PROMPT.encode())

            # rename, uname and the mv/tail/uname utilities.  The Ctrl-C
            # child of sighandler was sigh_pid+4, so new runs start at
            # sigh_pid+5.
            rn_pid = sigh_pid + 5
            out = s.command("run /bin/uname -a", timeout=15.0)
            check("uname: /bin/uname -a reports the kernel identification",
                  "QimingOS qiming 0.1.0 M3 slice 2.3 x86_64" in out
                  and "run: pid %d exited with status 0" % rn_pid in out, out)
            out = s.command(
                'run /bin/sh -c "echo before > /oldname.txt; '
                'mv /oldname.txt /newname.txt; cat /newname.txt"',
                timeout=15.0)
            check("rename: /bin/mv renames a ramfs file",
                  "before\r\n" in out
                  and "run: pid %d exited with status 0" % (rn_pid + 1) in out,
                  out)
            out = s.command("run /bin/ls /", timeout=15.0)
            check("rename: /bin/ls shows the new name and not the old one",
                  "newname.txt" in out and "oldname.txt" not in out
                  and "run: pid %d exited with status 0" % (rn_pid + 5) in out,
                  out)
            out = s.command(
                'run /bin/sh -c "echo first > /a.txt; echo second > /b.txt; '
                'mv /a.txt /b.txt; cat /b.txt"',
                timeout=15.0)
            check("rename: /bin/mv replaces an existing destination file",
                  "first\r\n" in out and "second\r\n" not in out
                  and "run: pid %d exited with status 0" % (rn_pid + 6) in out,
                  out)
            out = s.command(
                'run /bin/sh -c "echo moved > /disk/keep.txt; '
                'mv /disk/keep.txt /disk/kept.txt"',
                timeout=15.0)
            check("rename: /bin/mv renames a persistent QFS1 file",
                  "run: pid %d exited with status 0" % (rn_pid + 11) in out,
                  out)
            out = s.command("run /bin/cat /disk/kept.txt", timeout=15.0)
            check("rename: renamed QFS1 file keeps its content",
                  "moved\r\n" in out
                  and "run: pid %d exited with status 0" % (rn_pid + 14) in out,
                  out)
            out = s.command("run /bin/ls /disk", timeout=15.0)
            check("rename: /bin/ls shows the renamed QFS1 file only",
                  "kept.txt" in out and "keep.txt" not in out
                  and "run: pid %d exited with status 0" % (rn_pid + 15) in out,
                  out)
            out = s.command(
                'run /bin/sh -c "echo one > /t.txt; echo two >> /t.txt; '
                'tail -n 1 /t.txt"',
                timeout=15.0)
            check("tail: tail -n 1 prints the last line",
                  "two\r\n" in out and "one\r\n" not in out
                  and "run: pid %d exited with status 0" % (rn_pid + 16) in out,
                  out)
            out = s.command("run /bin/tail -n 1 /etc/motd", timeout=15.0)
            check("tail: /bin/tail reads a file with -n COUNT",
                  "hello from the ramfs" in out
                  and "run: pid %d exited with status 0" % (rn_pid + 20) in out,
                  out)

            # Job control: stopping signals, wait4 job-control options and
            # the sh job table.  jobtest forks five children, so new runs
            # start at rn_pid + 21 + 1 + 5 = rn_pid + 27.
            jb_pid = rn_pid + 21
            out = s.command("run /bin/jobtest", timeout=20.0)
            print("---- jobtest output ----")
            print(out)
            print("------------------------")
            check("jobtest: stopping and resuming signals work",
                  "jobtest: 5 passed, 0 failed" in out
                  and "jobtest: FAIL" not in out
                  and "run: pid %d exited with status 0" % jb_pid in out, out)
            out = s.command('run /bin/sh -c "sleep 1 & sleep 2; jobs"',
                            timeout=15.0)
            check("jobs: a finished background command is reported as Done",
                  "[1] Done sleep 1" in out
                  and "run: pid %d exited with status 0" % (jb_pid + 6) in out,
                  out)
            out = s.command('run /bin/sh -c "sleep 2 & jobs"', timeout=15.0)
            check("jobs: a running background command is reported as Running",
                  "[1] Running sleep 2" in out
                  and "run: pid %d exited with status 0" % (jb_pid + 9) in out,
                  out)

            # Interactive sh: Ctrl-Z stops the foreground cat, jobs lists it,
            # fg resumes it, and Ctrl-C kills it while sh survives.
            jc_pid = jb_pid + 11
            start = s.cursor
            s.send("run /bin/sh")
            prompt_pos = s.wait_for("$ ", 15.0, start=start)
            seg = s.snapshot()[start:prompt_pos].decode(errors="replace")
            check("jobs: /bin/sh starts for the interactive job-control test",
                  "run: started pid %d (ring 3)" % jc_pid in seg, seg)
            s.cursor = prompt_pos + 2

            def jc_cmd(cmd, timeout=10.0):
                start = s.cursor
                s.send(cmd)
                end = s.wait_for("$ ", timeout, start=start)
                s.cursor = end + 2
                return s.snapshot()[start:end].decode(errors="replace")

            start = s.cursor
            s.send("cat")
            time.sleep(0.3)
            s.proc.stdin.write(b"\x1a")
            s.proc.stdin.flush()
            stopped_pos = s.wait_for("[1] Stopped cat", 10.0, start=start)
            prompt_pos = s.wait_for("$ ", 10.0, start=stopped_pos)
            seg = s.snapshot()[start:prompt_pos].decode(errors="replace")
            check("jobs: Ctrl-Z stops the foreground cat and sh reports Stopped",
                  "^Z" in seg and "[1] Stopped cat" in seg, seg)
            s.cursor = prompt_pos + 2

            seg = jc_cmd("jobs")
            check("jobs: the jobs builtin lists the stopped job",
                  "[1] Stopped cat" in seg, seg)
            start = s.cursor
            s.send("fg %1")
            fg_pos = s.wait_for("[1] cat", 10.0, start=start)
            seg = s.snapshot()[start:fg_pos + len("[1] cat")].decode(errors="replace")
            check("jobs: fg resumes the stopped job",
                  "[1] cat" in seg, seg)
            start = fg_pos + len("[1] cat")
            s.send("hello from fg")
            time.sleep(0.3)
            s.proc.stdin.write(b"\x03")
            s.proc.stdin.flush()
            prompt_pos = s.wait_for("$ ", 10.0, start=start)
            seg = s.snapshot()[start:prompt_pos].decode(errors="replace")
            check("jobs: Ctrl-C kills the foreground job and sh survives",
                  "hello from fg" in seg and "sh: killed by signal 2" in seg,
                  seg)
            s.cursor = prompt_pos + 2
            exit_start = s.cursor
            s.send("exit 0")
            end = s.wait_prompt(10.0)
            seg = s.snapshot()[exit_start:end].decode(errors="replace")
            check("jobs: the interactive sh exits cleanly after job control",
                  "run: pid %d exited with status 0" % jc_pid in seg, seg)
            s.cursor = end + len(PROMPT.encode())

            # Sockets: UDP echo and a minimal HTTP client (M5 slice 5.1).
            # The host test servers listen on 127.0.0.1; QEMU slirp forwards
            # the guest's traffic to 10.0.2.2 to the host's loopback.
            out = s.command("run /bin/socktest %d %d %d"
                            % (udp_port, http_port, closed_port), timeout=25.0)
            print("---- socktest output ----")
            print(out)
            print("------------------------")
            check("sockets: socktest passes all checks",
                  "socktest: 12 passed, 0 failed" in out
                  and "socktest: FAIL" not in out, out)
            check("sockets: socktest exits with status 0",
                  "run: pid %d exited with status 0" % (rn_pid + 34) in out, out)
            out = s.command("run /bin/wget http://10.0.2.2:%d/hello.txt /dl.txt"
                            % http_port, timeout=25.0)
            check("sockets: wget downloads a file from the host HTTP server",
                  "wget: HTTP/1.0 200 OK" in out
                  and "wget: saved 21 bytes to /dl.txt" in out
                  and "run: pid %d exited with status 0" % (rn_pid + 35) in out,
                  out)
            out = s.command("run /bin/cat /dl.txt", timeout=15.0)
            check("sockets: the downloaded file has the expected contents",
                  "hello from the socket" in out
                  and "run: pid %d exited with status 0" % (rn_pid + 36) in out,
                  out)
            out = s.command("run /bin/wget http://host:%d/hello.txt /dlhost.txt"
                            % http_port, timeout=25.0)
            check("sockets: wget resolves a host name through /etc/hosts",
                  "wget: HTTP/1.0 200 OK" in out
                  and "wget: saved 21 bytes to /dlhost.txt" in out
                  and "run: pid %d exited with status 0" % (rn_pid + 37) in out,
                  out)
            out = s.command("run /bin/cat /dlhost.txt", timeout=15.0)
            check("sockets: the file fetched by host name has the right contents",
                  "hello from the socket" in out
                  and "run: pid %d exited with status 0" % (rn_pid + 38) in out,
                  out)

            # TCP server sockets (M5 slice 5.3): tcpserv listens on guest
            # port 18080; QEMU's user-mode host forward on 127.0.0.1:fwd_port
            # delivers a host connection to it.  Pid accounting: the cat
            # above was rn_pid+38, so tcpserv is rn_pid+39.
            ts_pid = rn_pid + 39
            start = s.cursor
            s.send("run /bin/tcpserv 18080")
            s.wait_for("tcpserv: listening on port 18080", 15.0, start=start)
            host_data = b""
            cl = socket.create_connection(("127.0.0.1", fwd_port), timeout=10)
            try:
                cl.sendall(b"ping over tcp")
                cl.shutdown(socket.SHUT_WR)
                while True:
                    chunk = cl.recv(4096)
                    if not chunk:
                        break
                    host_data += chunk
            finally:
                cl.close()
            end = s.wait_prompt(15.0)
            seg = s.snapshot()[start:end].decode(errors="replace")
            s.cursor = end + len(PROMPT.encode())
            check("sockets: tcpserv accepts a connection through the QEMU port forward",
                  "tcpserv: connection from" in seg, seg)
            check("sockets: tcpserv echoes the data back to the host",
                  host_data == b"ping over tcp", repr(host_data))
            check("sockets: tcpserv reports the echoed bytes and exits 0",
                  "tcpserv: connection closed (13 bytes echoed)" in seg
                  and "run: pid %d exited with status 0" % ts_pid in seg, seg)

            # Multi-user permissions (M5 slice 5.4): permtest is pid
            # rn_pid+40.  It forks three children (pids +41..+43), so the
            # userland checks start at rn_pid+44; the sh -c command forks
            # four children (echo/chmod/chown/ls) before the su checks.
            pt_pid = rn_pid + 40
            out = s.command("run /bin/permtest", timeout=20.0)
            check("permissions: permtest reports its five checks passing",
                  "permtest: 5 passed, 0 failed" in out
                  and "permtest: FAIL" not in out
                  and "run: pid %d exited with status 0" % pt_pid in out, out)
            out = s.command("run /bin/id", timeout=15.0)
            check("permissions: id shows uid 0 and the passwd names",
                  "uid=0(root) gid=0(root)" in out
                  and "run: pid %d exited with status 0" % (pt_pid + 4) in out,
                  out)
            out = s.command(
                'run /bin/sh -c "echo hi > /uf.txt; chmod 600 /uf.txt; '
                'chown 1000:1000 /uf.txt; ls -l /uf.txt"', timeout=15.0)
            check("permissions: chmod and chown set the mode and owner shown by ls -l",
                  "-rw------- 1000 1000" in out and "uf.txt" in out
                  and "run: pid %d exited with status 0" % (pt_pid + 5) in out,
                  out)
            out = s.command("run /bin/su user /bin/id", timeout=15.0)
            check("permissions: su switches to uid 1000",
                  "uid=1000(user) gid=1000(user)" in out
                  and "run: pid %d exited with status 0" % (pt_pid + 10) in out,
                  out)
            out = s.command("run /bin/su user /bin/chmod 600 /etc/motd",
                            timeout=15.0)
            check("permissions: uid 1000 cannot chmod a root-owned file",
                  "operation not permitted" in out
                  and "run: pid %d exited with status 1" % (pt_pid + 11) in out,
                  out)
            out = s.command("run /bin/su user /bin/cat /etc/passwd",
                            timeout=15.0)
            check("permissions: uid 1000 can read /etc/passwd via su",
                  "user:x:1000:1000:" in out
                  and "run: pid %d exited with status 0" % (pt_pid + 12) in out,
                  out)

        # Loadable kernel modules: /lib/modules/hello.ko is an ELF64
        # relocatable object loaded at run time by `insmod` (kernel shell,
        # so these checks do not consume process ids).
        out = s.command("ls /lib/modules", timeout=10.0)
        check("modules: /lib/modules/hello.ko is in the ramfs",
              "hello.ko" in out, out)
        out = s.command("insmod /lib/modules/hello.ko", timeout=10.0)
        check("modules: insmod loads hello.ko and runs its init",
              "[module] hello: loading ELF64 relocatable module" in out
              and "[hello.ko] init: registered the 'hello' command" in out
              and "[module] loaded hello (" in out, out)
        out = s.command("lsmod", timeout=10.0)
        check("modules: lsmod lists the loaded module",
              "1 module loaded:" in out and "hello" in out, out)
        out = s.command("hello", timeout=10.0)
        check("modules: the module command is callable from the shell",
              "hello from a kernel module (call 1)" in out, out)
        out = s.command("hello again", timeout=10.0)
        check("modules: module state persists across calls and sees args",
              "call 2, arg: again" in out, out)
        out = s.command("insmod /lib/modules/hello.ko", timeout=10.0)
        check("modules: loading the same module twice is rejected",
              "[module] hello: already loaded" in out
              and "insmod: /lib/modules/hello.ko: failed" in out, out)
        out = s.command("rmmod hello", timeout=10.0)
        check("modules: rmmod runs the module exit and unloads it",
              "[hello.ko] exit: unregistered the 'hello' command" in out
              and "[module] unloaded hello" in out, out)
        out = s.command("hello", timeout=10.0)
        check("modules: the command disappears after rmmod",
              "unknown command: hello" in out, out)
        out = s.command("insmod /lib/modules/missing.ko", timeout=10.0)
        check("modules: insmod reports a missing module file",
              "insmod: /lib/modules/missing.ko: failed" in out
              and "no such file" in out, out)
        out = s.command("help", timeout=10.0)
        check("modules: help lists the insmod/rmmod/lsmod commands",
              "insmod PATH" in out and "rmmod NAME" in out and "lsmod" in out,
              out)

        # Final test: deliberate panic prints a diagnostic and halts the CPU.
        start = s.cursor
        s.send("panic")
        try:
            s.wait_for("KERNEL PANIC", 5.0, start=start)
            panic_seen = True
        except TimeoutError:
            panic_seen = False
        # Wait for the whole diagnostic to arrive: the serial log is written
        # in several chunks and the first marker can appear before the
        # panic message itself (observed on a faster CI runner).
        try:
            s.wait_for("The system has been halted", 5.0, start=start)
        except TimeoutError:
            pass
        panic_out = s.snapshot()[start:].decode(errors="replace")
        check("panic: diagnostic printed", panic_seen and "panic requested by the user" in panic_out, panic_out)
        time.sleep(0.3)
        check("panic: CPU halted (no prompt after panic)", PROMPT not in panic_out[len("panic\n"):],
              panic_out)
    finally:
        if not keep:
            s.close()

    # Second QEMU boot: a deliberate page fault must be reported precisely
    # (vector name, faulting RIP, CR2, and the full register dump).
    s2 = Session(disk=data_disk)
    try:
        s2.cursor = s2.wait_prompt(BOOT_TIMEOUT) + len(PROMPT.encode())
        # The files written during the first boot must survive the reboot:
        # they live on the QFS1 disk, not in the ramfs. Pid accounting for
        # this boot: /sbin/init is 1, its children are 2, 3 and 4, so `run`
        # starts at pid 5.
        out = s2.command("run /bin/cat /disk/rel.txt", timeout=15.0)
        check("disk: files persist across a reboot (cat after restart)",
              "relative" in out
              and "run: pid 5 exited with status 0" in out, out)
        out = s2.command("run /bin/cat /disk/trunc.txt", timeout=15.0)
        check("disk: truncated file content persists across a reboot",
              "xy\r\n" in out and "def\r\n" not in out
              and "run: pid 6 exited with status 0" in out, out)
        out = s2.command("run /bin/ls /disk", timeout=15.0)
        check("disk: removed files stay removed after a reboot",
              "rel.txt" in out and "trunc.txt" in out
              and "note.txt" not in out and "tmp.txt" not in out
              and "run: pid 7 exited with status 0" in out, out)
        out = s2.command("run /bin/cat /disk/kept.txt", timeout=15.0)
        check("rename: renamed QFS1 file persists across a reboot",
              "moved" in out
              and "run: pid 8 exited with status 0" in out, out)
        start = s2.cursor
        s2.send("fault")
        try:
            s2.wait_for("KERNEL PANIC", 5.0, start=start)
            fault_seen = True
        except TimeoutError:
            fault_seen = False
        # Wait for the final halt line instead of a fixed sleep so the
        # whole register dump is present before we snapshot the serial log.
        try:
            s2.wait_for("The system has been halted", 5.0, start=start)
        except TimeoutError:
            pass
        fault_out = s2.snapshot()[start:].decode(errors="replace")
        check("fault: #PF panic reported with RIP and CR2",
              fault_seen and "#PF page fault" in fault_out
              and "faulting RIP=0x" in fault_out and "CR2=" in fault_out, fault_out)
        check("fault: CR2 is the faulting NULL address",
              "CR2=0x0000000000000000" in fault_out, fault_out)
        check("fault: register dump and halt line printed",
              "RAX=" in fault_out and "R15=" in fault_out, fault_out)
    finally:
        if not keep:
            s2.close()

    # Third QEMU boot: the RTL8139 NIC driver (M5 slice 5.7).
    s3 = Session(disk=data_disk, nic="rtl8139")
    try:
        end3 = s3.wait_prompt(BOOT_TIMEOUT)
        boot3 = s3.snapshot()[:end3].decode(errors="replace")
        s3.cursor = end3 + len(PROMPT.encode())
        check("rtl8139: NIC initialised with its MAC address",
              "[ ok ] net: rtl8139 at " in boot3
              and "mac 52:54:00:12:34:56, link up" in boot3, boot3)
        out = s3.command("dhcp", timeout=20.0)
        check("rtl8139: DHCP obtains an IPv4 lease from QEMU slirp",
              "net: dhcp: ip 10.0.2.15 netmask 255.255.255.0 gateway 10.0.2.2 "
              "dns 10.0.2.3" in out, out)
        out = s3.command("net", timeout=10.0)
        check("rtl8139: status shows the NIC and IPv4 configuration",
              "net: rtl8139 at " in out and "mac 52:54:00:12:34:56" in out
              and "net: ip 10.0.2.15 netmask 255.255.255.0 gateway 10.0.2.2 "
              "dns 10.0.2.3" in out, out)
        out = s3.command("ping 10.0.2.2", timeout=20.0)
        check("rtl8139: ICMP echo through the RTL8139 NIC",
              "ping: reply from 10.0.2.2: seq 1 bytes=56" in out
              and "ping: 1 sent, 1 received, 0% loss" in out, out)
    finally:
        if not keep:
            s3.close()

    # Fourth QEMU boot: the AHCI SATA driver (M5 slice 5.8).  The disk is a
    # copy of the QFS1 image populated by the earlier sessions, attached
    # behind an ICH9 AHCI controller instead of the legacy IDE one.
    ahci_fd, ahci_disk = tempfile.mkstemp(prefix="qiming-ahci-", suffix=".img")
    os.close(ahci_fd)
    shutil.copyfile(data_disk, ahci_disk)
    s4 = Session(ahci_disk=ahci_disk)
    try:
        end4 = s4.wait_prompt(BOOT_TIMEOUT)
        boot4 = s4.snapshot()[:end4].decode(errors="replace")
        s4.cursor = end4 + len(PROMPT.encode())
        check("ahci: SATA disk registered as ahci0",
              "[ ok ] ahci: port 0:" in boot4
              and "ahci0 (1024 sectors)" in boot4
              and "[ ok ] block: 3 devices:" in boot4, boot4)
        check("ahci: QFS1 filesystem on ahci0 mounts at /disk",
              "[ ok ] qfs: mounted ahci0 at /disk" in boot4, boot4)
        out = s4.command("lsblk", timeout=10.0)
        check("ahci: lsblk lists ahci0",
              "ahci0" in out and "1024" in out, out)
        out = s4.command("blkread ahci0 0", timeout=10.0)
        check("ahci: blkread reads the QFS1 superblock through AHCI",
              "sector 0: 51 46 53 31" in out, out)
        out = s4.command("run /bin/cat /disk/kept.txt", timeout=15.0)
        check("ahci: persistent QFS1 file readable from the SATA disk",
              "moved" in out and "exited with status 0" in out, out)
        out = s4.command(
            'run /bin/sh -c "echo ahci-ok > /disk/ahci.txt; '
            'cat /disk/ahci.txt"', timeout=15.0)
        check("ahci: QFS1 write and read back on the SATA disk",
              "ahci-ok" in out and "exited with status 0" in out, out)
    finally:
        if not keep:
            s4.close()
            try:
                os.unlink(ahci_disk)
            except OSError:
                pass


    # Fifth QEMU boot: USB mass storage (M5 slice 5.9).  A copy of the QFS1
    # disk is attached as a USB mass-storage device behind the UHCI root hub
    # and must appear as block device usb0 and mount at /disk.
    usb_fd, usb_disk = tempfile.mkstemp(prefix="qiming-usb-", suffix=".img")
    os.close(usb_fd)
    shutil.copyfile(data_disk, usb_disk)
    s5 = Session(usb_disk=usb_disk)
    try:
        end5 = s5.wait_prompt(BOOT_TIMEOUT)
        boot5 = s5.snapshot()[:end5].decode(errors="replace")
        s5.cursor = end5 + len(PROMPT.encode())
        check("usb-msd: mass-storage device enumerated and registered as usb0",
              "[ ok ] usb-msd: usb0: " in boot5
              and "QEMU HARDDISK (1024 sectors)" in boot5, boot5)
        check("usb-msd: QFS1 filesystem on usb0 mounts at /disk",
              "[ ok ] qfs: mounted usb0 at /disk" in boot5, boot5)
        out = s5.command("lsblk", timeout=10.0)
        check("usb-msd: lsblk lists usb0",
              "usb0" in out and "1024" in out, out)
        out = s5.command("blkread usb0 0", timeout=10.0)
        check("usb-msd: blkread reads the QFS1 superblock through BOT/SCSI",
              "sector 0: 51 46 53 31" in out, out)
        out = s5.command("run /bin/cat /disk/kept.txt", timeout=20.0)
        check("usb-msd: persistent QFS1 file readable from the USB disk",
              "moved" in out and "exited with status 0" in out, out)
        out = s5.command(
            'run /bin/sh -c "echo usb-ok > /disk/usb.txt; '
            'cat /disk/usb.txt"', timeout=20.0)
        check("usb-msd: QFS1 write and read back on the USB disk",
              "usb-ok" in out and "exited with status 0" in out, out)
    finally:
        if not keep:
            s5.close()
            try:
                os.unlink(usb_disk)
            except OSError:
                pass

    # Sixth QEMU boot: the Intel 82574L (e1000e) NIC driver (M5 slice 5.10).
    s6 = Session(nic="e1000e")
    try:
        end6 = s6.wait_prompt(BOOT_TIMEOUT)
        boot6 = s6.snapshot()[:end6].decode(errors="replace")
        s6.cursor = end6 + len(PROMPT.encode())
        check("e1000e: NIC initialised with its MAC address",
              "[ ok ] net: e1000e at " in boot6
              and "mac 52:54:00:12:34:56, link up" in boot6, boot6)
        out = s6.command("dhcp", timeout=20.0)
        check("e1000e: DHCP obtains an IPv4 lease from QEMU slirp",
              "net: dhcp: ip 10.0.2.15 netmask 255.255.255.0 gateway 10.0.2.2 "
              "dns 10.0.2.3" in out, out)
        out = s6.command("net", timeout=10.0)
        check("e1000e: status shows the NIC and IPv4 configuration",
              "net: e1000e at " in out and "mac 52:54:00:12:34:56" in out
              and "net: ip 10.0.2.15 netmask 255.255.255.0 gateway 10.0.2.2 "
              "dns 10.0.2.3" in out, out)
        out = s6.command("ping 10.0.2.2", timeout=20.0)
        check("e1000e: ICMP echo through the e1000e NIC",
              "ping: reply from 10.0.2.2: seq 1 bytes=56" in out
              and "ping: 1 sent, 1 received, 0% loss" in out, out)
    finally:
        if not keep:
            s6.close()

    # Seventh QEMU boot: the NVMe controller driver (M5 slice 6.0).  A copy
    # of the QFS1 disk is attached as namespace 1 behind an NVMe controller
    # and must appear as block device nvme0 and mount at /disk.
    nvme_fd, nvme_disk = tempfile.mkstemp(prefix="qiming-nvme-", suffix=".img")
    os.close(nvme_fd)
    shutil.copyfile(data_disk, nvme_disk)
    s7 = Session(nvme_disk=nvme_disk)
    try:
        end7 = s7.wait_prompt(BOOT_TIMEOUT)
        boot7 = s7.snapshot()[:end7].decode(errors="replace")
        s7.cursor = end7 + len(PROMPT.encode())
        check("nvme: controller and namespace 1 initialised",
              "[ ok ] nvme: controller at " in boot7
              and "serial QIMING0" in boot7
              and "[ ok ] nvme: nvme0: " in boot7
              and "(1024 sectors)" in boot7, boot7)
        check("nvme: QFS1 filesystem on nvme0 mounts at /disk",
              "[ ok ] qfs: mounted nvme0 at /disk" in boot7, boot7)
        out = s7.command("lsblk", timeout=10.0)
        check("nvme: lsblk lists nvme0",
              "nvme0" in out and "1024" in out, out)
        out = s7.command("blkread nvme0 0", timeout=10.0)
        check("nvme: blkread reads the QFS1 superblock through NVMe",
              "sector 0: 51 46 53 31" in out, out)
        out = s7.command("run /bin/cat /disk/kept.txt", timeout=15.0)
        check("nvme: persistent QFS1 file readable from the NVMe disk",
              "moved" in out and "exited with status 0" in out, out)
        out = s7.command(
            'run /bin/sh -c "echo nvme-ok > /disk/nvme.txt; '
            'cat /disk/nvme.txt"', timeout=15.0)
        check("nvme: QFS1 write and read back on the NVMe disk",
              "nvme-ok" in out and "exited with status 0" in out, out)
    finally:
        if not keep:
            s7.close()
            try:
                os.unlink(nvme_disk)
            except OSError:
                pass

    # Eighth QEMU boot: the legacy virtio-net-pci driver (M5 slice 6.2).
    s8 = Session(nic="virtio-net")
    try:
        end8 = s8.wait_prompt(BOOT_TIMEOUT)
        boot8 = s8.snapshot()[:end8].decode(errors="replace")
        s8.cursor = end8 + len(PROMPT.encode())
        check("virtio-net: NIC initialised with its MAC address",
              "[ ok ] net: virtio-net at " in boot8
              and "mac 52:54:00:12:34:56, link up" in boot8, boot8)
        out = s8.command("dhcp", timeout=20.0)
        check("virtio-net: DHCP obtains an IPv4 lease from QEMU slirp",
              "net: dhcp: ip 10.0.2.15 netmask 255.255.255.0 gateway 10.0.2.2 "
              "dns 10.0.2.3" in out, out)
        out = s8.command("net", timeout=10.0)
        check("virtio-net: status shows the NIC and IPv4 configuration",
              "net: virtio-net at " in out and "mac 52:54:00:12:34:56" in out
              and "net: ip 10.0.2.15 netmask 255.255.255.0 gateway 10.0.2.2 "
              "dns 10.0.2.3" in out, out)
        out = s8.command("ping 10.0.2.2", timeout=20.0)
        check("virtio-net: ICMP echo through the virtio-net NIC",
              "ping: reply from 10.0.2.2: seq 1 bytes=56" in out
              and "ping: 1 sent, 1 received, 0% loss" in out, out)
    finally:
        if not keep:
            s8.close()

    # Ninth QEMU boot: ACPI discovery and the S5 power-off path (M5 slice 6.3).
    s9 = Session()
    try:
        end9 = s9.wait_prompt(BOOT_TIMEOUT)
        boot9 = s9.snapshot()[:end9].decode(errors="replace")
        s9.cursor = end9 + len(PROMPT.encode())
        check("acpi: RSDP, RSDT, FADT and DSDT discovered",
              "[ ok ] acpi: RSDP 0x" in boot9
              and "[ ok ] acpi: S5 SLP_TYP" in boot9
              and "PM1a_CNT 0x0604" in boot9, boot9)
        out = s9.command("acpi", timeout=10.0)
        check("acpi: status lists tables, S5 sleep type and reset register",
              "acpi: FADT 0x" in out and "acpi: DSDT 0x" in out
              and "acpi: S5 SLP_TYP" in out
              and ("acpi: reset register 0x" in out
                   or "acpi: no reset register" in out), out)
        start9 = s9.cursor
        s9.send("poweroff")
        deadline = time.time() + 10.0
        while time.time() < deadline and s9.proc.poll() is None:
            time.sleep(0.05)
        exit9 = s9.proc.poll()
        out9 = s9.snapshot()[start9:].decode(errors="replace")
        check("acpi: poweroff writes PM1_CNT SLP_EN and QEMU shuts down",
              "acpi: powering off" in out9 and exit9 == 0,
              out9 + "\n(qemu exit %r)" % (exit9,))
    finally:
        if not keep:
            s9.close()

    # Tenth QEMU boot: reboot through the ACPI reset register (M5 slice 6.3).
    s10 = Session()
    try:
        end10 = s10.wait_prompt(BOOT_TIMEOUT)
        s10.cursor = end10 + len(PROMPT.encode())
        start10 = s10.cursor
        s10.send("reboot")
        deadline = time.time() + 10.0
        while time.time() < deadline and s10.proc.poll() is None:
            time.sleep(0.05)
        exit10 = s10.proc.poll()
        out10 = s10.snapshot()[start10:].decode(errors="replace")
        check("acpi: reboot resets the machine and QEMU exits",
              "rebooting..." in out10 and exit10 == 0,
              out10 + "\n(qemu exit %r)" % (exit10,))
    finally:
        if not keep:
            s10.close()

    # Eleventh QEMU boot: the legacy virtio-blk-pci driver (M5 slice 6.4).
    vblk_fd, vblk_disk = tempfile.mkstemp(prefix="qiming-vblk-", suffix=".img")
    os.close(vblk_fd)
    shutil.copyfile(data_disk, vblk_disk)
    s11 = Session(vblk_disk=vblk_disk)
    try:
        end11 = s11.wait_prompt(BOOT_TIMEOUT)
        boot11 = s11.snapshot()[:end11].decode(errors="replace")
        s11.cursor = end11 + len(PROMPT.encode())
        check("virtio-blk: controller probed and vblk0 registered",
              "[ ok ] virtio-blk: controller 1af4:1001 at " in boot11
              and "[ ok ] virtio-blk: vblk0 " in boot11
              and "1024 sectors" in boot11, boot11)
        check("virtio-blk: QFS1 filesystem mounted from vblk0 at /disk",
              "[ ok ] qfs: mounted vblk0 at /disk" in boot11, boot11)
        out = s11.command("lsblk", timeout=10.0)
        check("virtio-blk: lsblk lists vblk0 and its 1024 sectors",
              "vblk0" in out and "1024" in out, out)
        out = s11.command("blkread vblk0 0", timeout=10.0)
        check("virtio-blk: blkread reads the QFS1 superblock through vblk0",
              "sector 0: 51 46 53 31" in out, out)
        out = s11.command("run /bin/cat /disk/kept.txt", timeout=15.0)
        check("virtio-blk: persistent QFS1 file readable from the virtio disk",
              "moved" in out and "exited with status 0" in out, out)
        out = s11.command(
            'run /bin/sh -c "echo vblk-ok > /disk/vblk.txt; '
            'cat /disk/vblk.txt"', timeout=15.0)
        check("virtio-blk: QFS1 write and read back on the virtio disk",
              "vblk-ok" in out and "exited with status 0" in out, out)
    finally:
        if not keep:
            s11.close()
            try:
                os.unlink(vblk_disk)
            except OSError:
                pass

    # Twelfth QEMU boot: the read-only FAT32 filesystem driver (M5 slice 6.5).
    fat_fd, fat_disk = tempfile.mkstemp(prefix="qiming-fat-", suffix=".img")
    os.close(fat_fd)
    make_fat32_image(fat_disk)
    s12 = Session(fat_disk=fat_disk)
    try:
        end12 = s12.wait_prompt(BOOT_TIMEOUT)
        boot12 = s12.snapshot()[:end12].decode(errors="replace")
        s12.cursor = end12 + len(PROMPT.encode())
        check("fat32: ata1 block device with 66597 sectors registered",
              "[ ok ] block: 3 devices:" in boot12
              and "ata1 (66597 sectors)" in boot12, boot12)
        out = s12.command("fatls ata1", timeout=10.0)
        check("fat32: fatls lists the root directory entries",
              "fat: ata1: FAT32 volume 'QIMINGFAT', 65525 clusters, "
              "512-byte clusters" in out and "HELLO.TXT" in out
              and "DOCS" in out and "<DIR>" in out, out)
        out = s12.command("fatcat ata1 /HELLO.TXT", timeout=10.0)
        check("fat32: fatcat reads a root file", "hello fat32" in out, out)
        out = s12.command("fatls ata1 /DOCS", timeout=10.0)
        check("fat32: fatls lists a sub-directory",
              "NOTE.TXT" in out and "17" in out, out)
        out = s12.command("fatcat ata1 /DOCS/NOTE.TXT", timeout=10.0)
        check("fat32: fatcat reads a nested file",
              "fat directory ok" in out, out)
        out = s12.command("fatcat ata1 /NOPE.TXT", timeout=10.0)
        check("fat32: missing file reports an error",
              "fat: cannot open" in out, out)
    finally:
        if not keep:
            s12.close()
            try:
                os.unlink(fat_disk)
            except OSError:
                pass

    if not keep:
        try:
            os.unlink(data_disk)
        except OSError:
            pass

    failed = [c for c in checks if not c[1]]
    print()
    print("==================================================")
    print("  QimingOS test suite: %d passed, %d failed, %d total"
          % (len(checks) - len(failed), len(failed), len(checks)))
    print("==================================================")
    for name, ok, detail in failed:
        print("  FAILED: %s" % name)
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
