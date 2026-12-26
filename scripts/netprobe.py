#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
import os, subprocess, sys, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
IMAGE = os.path.join(ROOT, "build", "qiming.img")

cmd = [
    os.environ.get("QEMU", "qemu-system-x86_64"),
    "-drive", "format=raw,file=" + IMAGE,
    "-m", os.environ.get("QEMU_MEM", "2048M"),
    "-display", "none",
    "-serial", "stdio",
    "-monitor", "none",
    "-no-reboot",
]
if os.environ.get("QEMU_EXTRA"):
    cmd += os.environ["QEMU_EXTRA"].split()
p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
buf = bytearray()

def wait_for(needle, start=0, timeout=10.0):
    n = needle.encode()
    deadline = time.time() + timeout
    while time.time() < deadline:
        data = bytes(buf)
        if data.find(n, start) >= 0:
            return True
        chunk = p.stdout.read(1)
        if not chunk:
            break
        buf.extend(chunk)
    return False

if not wait_for("qiming> ", 0, 25):
    print("no prompt; tail:", bytes(buf[-800:]).decode(errors="replace"))
    p.kill()
    sys.exit(1)
cmds = sys.argv[1:] or ["lspci", "net", "dhcp", "net", "ping 10.0.2.2", "ping 10.0.2.2 2"]
for c in cmds:
    start = len(buf)
    p.stdin.write(c.encode() + b"\n")
    p.stdin.flush()
    ok = wait_for("qiming> ", start, 15)
    print("=== " + c + " ===")
    print(bytes(buf[start:]).decode(errors="replace"))
    if not ok:
        break
p.kill()
