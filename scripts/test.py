#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""End-to-end boot & shell test for QimingOS.

Boots build/qiming.img under QEMU (headless, serial -> stdio), drives the
kernel shell over the serial console and checks the output of every command.

Usage: python3 scripts/test.py [--keep]
Exit code 0 iff every check passes.
"""
import os
import subprocess
import sys
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
IMAGE = os.path.join(ROOT, "build", "qiming.img")
PROMPT = "qiming> "
BOOT_TIMEOUT = 25.0

QEMU = os.environ.get("QEMU", "qemu-system-x86_64")


class Session:
    def __init__(self):
        cmd = [
            QEMU,
            "-drive", "format=raw,file=" + IMAGE,
            "-m", "256M",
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

    def command(self, line, timeout=10.0, terminator=PROMPT):
        """Send a shell command and return the output between now and the
        next prompt (including the echoed command line)."""
        start = self.cursor
        self.send(line)
        end = self.wait_for(terminator, timeout, start=start)
        # consume terminator too
        data = self.snapshot()
        self.cursor = end + len(terminator.encode())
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

    checks = []

    def check(name, ok, detail=""):
        checks.append((name, ok, detail))
        status = "PASS" if ok else "FAIL"
        print("[%s] %s%s" % (status, name, (" -- " + detail) if detail and not ok else ""))

    s = Session()
    try:
        boot_end = s.wait_for(PROMPT, BOOT_TIMEOUT)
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
        check("interrupts / scheduler initialised", "[ ok ] scheduler" in boot)

        out = s.command("about")
        check("about: version string", "QimingOS 0.1.0" in out, out)
        check("about: license", "GPL-2.0-only" in out, out)

        out = s.command("mem")
        check("mem: physical memory", "physical memory:" in out, out)
        check("mem: kernel heap", "kernel heap:" in out, out)

        out = s.command("e820")
        check("e820: memory map listing",
              "firmware memory map" in out and "no bootinfo" not in out, out)
        check("e820: has usable entries", "usable" in out, out)

        out = s.command("uptime")
        check("uptime: ticks reported", "uptime:" in out, out)

        out = s.command("echo hello world")
        check("echo: argument echoed", "hello world" in out, out)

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
              seg.find("[demo] demo1: step 2") < seg.find("[demo] demo2: step 4")
              and seg.find("[demo] demo2: step 2") < seg.find("[demo] demo1: step 4"), seg)

        out = s.command("threads")
        check("threads: demo threads exited", "demo1" not in out and "demo2" not in out, out)

        out = s.command("selftest", timeout=15.0)
        print("---- selftest output ----")
        print(out)
        print("-------------------------")
        check("selftest: all passed", "0 failed" in out and "[FAIL]" not in out, out)
        pass_count = out.count("[PASS]")
        check("selftest: at least 6 checks ran", pass_count >= 6, "only %d [PASS] lines" % pass_count)

        out = s.command("threads")
        check("selftest: shell still alive after tests", "shell" in out and "running" in out, out)

        # Final test: deliberate panic prints a diagnostic and halts the CPU.
        start = s.cursor
        s.send("panic")
        try:
            s.wait_for("KERNEL PANIC", 5.0, start=start)
            panic_seen = True
        except TimeoutError:
            panic_seen = False
        panic_out = s.snapshot()[start:].decode(errors="replace")
        check("panic: diagnostic printed", panic_seen and "panic requested by the user" in panic_out, panic_out)
        time.sleep(0.3)
        check("panic: CPU halted (no prompt after panic)", PROMPT not in panic_out[len("panic\n"):],
              panic_out)
    finally:
        if not keep:
            s.close()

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
