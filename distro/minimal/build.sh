#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
#
# QimingOS minimal distro recipe: build the kernel, the userland, a demo
# package and a bootable El Torito ISO in one command.
#
# Usage: distro/minimal/build.sh [--userland PATH] [--no-smoke] [--help]
#
# Environment:
#   QIMING_USERLAND  path to a qiming-userland checkout (default: the
#                    sibling directory ../qiming-userland next to the
#                    kernel tree, otherwise a shallow clone into out/)
#   QEMU_MEM         memory for the boot smoke test (default 2048M)
#
# Outputs (in distro/minimal/out):
#   qiming-minimal.iso        bootable CD image
#   qiming-minimal.img        raw disk image (same layout)
#   qiming-minimal-data.img   QFS1 data disk (/disk)
#   manifest.txt, SHA256SUMS, smoke.log
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
KERNEL_DIR="$(cd "$HERE/../.." && pwd)"
OUT="$HERE/out"
SMOKE=1
USERLAND="${QIMING_USERLAND:-}"

usage() {
    sed -n '3,10p' "$0" | sed 's/^# \{0,1\}//'
}

while [ $# -gt 0 ]; do
    case "$1" in
        --userland)
            [ $# -ge 2 ] || { echo "distro: --userland needs a path" >&2; exit 2; }
            USERLAND="$2"
            shift 2
            ;;
        --no-smoke) SMOKE=0; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "distro: unknown option $1" >&2; usage >&2; exit 2 ;;
    esac
done

for tool in gcc ld nasm python3 make; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "distro: missing required tool: $tool" >&2
        exit 1
    fi
done

rm -rf "$OUT"
mkdir -p "$OUT"

# 1. Locate (or fetch) the userland repository.
if [ -z "$USERLAND" ]; then
    if [ -f "$KERNEL_DIR/../qiming-userland/Makefile" ]; then
        USERLAND="$KERNEL_DIR/../qiming-userland"
    elif [ -n "${USERLAND_DIR:-}" ] && [ -f "$USERLAND_DIR/Makefile" ]; then
        USERLAND="$USERLAND_DIR"
    else
        echo "distro: cloning qiming-userland into $OUT/userland"
        git clone --depth 1 https://github.com/917854188/qiming-userland.git \
            "$OUT/userland"
        USERLAND="$OUT/userland"
    fi
fi
USERLAND="$(cd "$USERLAND" && pwd)"
[ -f "$USERLAND/Makefile" ] || {
    echo "distro: $USERLAND is not a qiming-userland checkout" >&2
    exit 1
}

# 2. Assemble the initrd overlay and build the distro package with mkpkg.
mkdir -p "$OUT/overlay"
cp -a "$HERE/overlay/." "$OUT/overlay/"
python3 "$KERNEL_DIR/tools/mkpkg.py" "$OUT/overlay/repo" welcome 1.0.0 x86_64 \
    "Minimal QimingOS distro package" \
    "$HERE/pkg/usr/share/welcome.txt:usr/share/welcome.txt"

# 3. Build the userland and the kernel (out-of-tree BUILD, distro config,
#    initrd overlay merged by tools/mkinitrd.py).
make -s -C "$USERLAND"
make -s -C "$KERNEL_DIR" \
    BUILD="$OUT/build" \
    CONFIG_FILE="$HERE/config" \
    USERLAND_DIR="$USERLAND" \
    INITRD_OVERLAY="$OUT/overlay" \
    image iso

# 4. Collect the artifacts and write the manifest and checksums.
cp "$OUT/build/qiming.iso" "$OUT/qiming-minimal.iso"
cp "$OUT/build/qiming.img" "$OUT/qiming-minimal.img"
cp "$OUT/build/data.img" "$OUT/qiming-minimal-data.img"
{
    echo "QimingOS minimal distro"
    echo "kernel: $(git -C "$KERNEL_DIR" rev-parse --short HEAD 2>/dev/null || echo source-tree)"
    echo "userland: $(git -C "$USERLAND" rev-parse --short HEAD 2>/dev/null || echo source-tree)"
    echo "files:"
    for f in qiming-minimal.iso qiming-minimal.img qiming-minimal-data.img; do
        printf '  %s %s bytes\n' "$f" "$(stat -c %s "$OUT/$f")"
    done
} > "$OUT/manifest.txt"
( cd "$OUT" && sha256sum qiming-minimal.iso qiming-minimal.img \
    qiming-minimal-data.img manifest.txt > SHA256SUMS )
echo "distro: built $OUT/qiming-minimal.iso ($(stat -c %s "$OUT/qiming-minimal.iso") bytes)"

# 5. Boot the ISO in QEMU and wait for the ring-3 distro's ramfs and prompt.
if [ "$SMOKE" = 1 ]; then
    if ! command -v qemu-system-x86_64 >/dev/null 2>&1; then
        echo "distro: qemu-system-x86_64 not found, skipping the boot smoke test"
    else
        timeout 20 qemu-system-x86_64 -cdrom "$OUT/qiming-minimal.iso" -boot d \
            < /dev/null \
            -drive format=raw,file="$OUT/build/data.img",index=1,if=ide \
            -m "${QEMU_MEM:-2048M}" -display none -serial stdio -monitor none \
            -no-reboot > "$OUT/smoke.log" 2>&1 || true
        if ! grep -q "ramfs mounted at / (" "$OUT/smoke.log" || \
           ! grep -q "qiming> " "$OUT/smoke.log"; then
            echo "distro: boot smoke test failed (see $OUT/smoke.log)" >&2
            tail -20 "$OUT/smoke.log" >&2 || true
            exit 1
        fi
        echo "distro: boot smoke test passed (ring 3 reached the shell prompt)"
    fi
fi
