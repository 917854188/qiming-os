#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Capture a screenshot of the VGA text console in headless QEMU.
#
# Usage: scripts/screenshot.sh [output.png]     (default: build/screen.png)
#
# Boots build/qiming.img with no display and asks the QEMU monitor for a
# screendump after the kernel has had time to print its banner, then converts
# the PPM to PNG with scripts/ppm2png.py. Run from the repository root after
# `make`.
set -eu

out="${1:-build/screen.png}"
tmpdir="$(mktemp -d)"
trap 'rm -rf "$tmpdir"' EXIT

if [ ! -f build/qiming.img ]; then
    echo "screenshot: build/qiming.img not found — run make first" >&2
    exit 1
fi

boot_wait_secs="${QEMU_WAIT_SECS:-8}"
(
    sleep "$boot_wait_secs"
    printf 'screendump %s\n' "$tmpdir/screen.ppm"
    sleep 1
    printf 'quit\n'
) | qemu-system-x86_64 -drive format=raw,file=build/qiming.img -m 256M \
    -display none -serial file:"$tmpdir/serial.log" -monitor stdio -no-reboot \
    >/dev/null 2>&1

python3 scripts/ppm2png.py "$tmpdir/screen.ppm" "$out"
echo "screenshot: wrote $out"
