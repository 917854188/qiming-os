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
drive, `-display none -serial stdio -monitor none -no-reboot`, waits for the
`qiming> ` prompt, drives the serial shell (about command, mem, e820, uptime,
echo, threads, demo, selftest, panic), and reports `X passed, Y failed`.
It exits non-zero if any check fails. QEMU is killed at the end.

Requirements: `qemu-system-x86_64`, Python 3.8+, `make`, `gcc`, `ld`,
`objcopy`, `nasm`. On Debian/Ubuntu run `tools/setup-server.sh`.

## Debugging boot problems

QEMU has no VGA output with `-display none`, so use one of:

```sh
# one-shot: boot headless, dump the VGA text screen, convert to PNG
scripts/screenshot.sh build/screen.png

# serial log to file
qemu-system-x86_64 -drive format=raw,file=build/qiming.img -m 256M \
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
  `scripts/test.py` using `wait_for()` and `command()` helpers.
- Keep tests deterministic (avoid wall-clock-sensitive assertions beyond
  generous timeouts).

## CI

`.github/workflows/ci.yml` runs `make` and `scripts/test.py` on every push to
`main` and every pull request, and uploads the built image as an artifact.
Other hosts (Gitee, GitLab, self-hosted) can reuse the same two commands.
