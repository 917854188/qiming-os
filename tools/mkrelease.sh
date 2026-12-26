#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
#
# Build a QimingOS release set: source tarballs, bootable images, userland
# binaries, release notes and a (optionally signed) SHA256SUMS file.
#
# Usage: tools/mkrelease.sh [--out DIR] [--version VER] [--userland PATH]
#                           [--no-build] [--no-smoke] [--help]
#
# Environment:
#   QIMING_USERLAND  path to a qiming-userland checkout (default: sibling
#                    ../qiming-userland next to the kernel tree)
#   SIGN_KEY         gpg key id/fingerprint; when set, SHA256SUMS is signed
#                    into SHA256SUMS.asc (gpg --detach-sign --armor)
#   QEMU_MEM         memory for the ISO boot smoke test (default 2048M)
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
KERNEL_DIR="$(cd "$HERE/.." && pwd)"
OUT="$KERNEL_DIR/build/release"
VERSION=""
USERLAND="${QIMING_USERLAND:-}"
DO_BUILD=1
SMOKE=1

usage() {
    sed -n '3,16p' "$0" | sed 's/^# \{0,1\}//'
}

while [ $# -gt 0 ]; do
    case "$1" in
        --out)
            [ $# -ge 2 ] || { echo "release: --out needs a directory" >&2; exit 2; }
            OUT="$2"; shift 2 ;;
        --version)
            [ $# -ge 2 ] || { echo "release: --version needs a value" >&2; exit 2; }
            VERSION="$2"; shift 2 ;;
        --userland)
            [ $# -ge 2 ] || { echo "release: --userland needs a path" >&2; exit 2; }
            USERLAND="$2"; shift 2 ;;
        --no-build) DO_BUILD=0; shift ;;
        --no-smoke) SMOKE=0; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "release: unknown option $1" >&2; usage >&2; exit 2 ;;
    esac
done

if [ -z "$VERSION" ]; then
    VERSION="$(git -C "$KERNEL_DIR" describe --tags --always --dirty 2>/dev/null || echo 0.1.0-dev)"
fi

# Locate the userland checkout.
if [ -z "$USERLAND" ] && [ -n "${USERLAND_DIR:-}" ] && [ -f "$USERLAND_DIR/Makefile" ]; then
    USERLAND="$USERLAND_DIR"
fi
if [ -z "$USERLAND" ] && [ -f "$KERNEL_DIR/../qiming-userland/Makefile" ]; then
    USERLAND="$KERNEL_DIR/../qiming-userland"
fi
if [ -z "$USERLAND" ] || [ ! -f "$USERLAND/Makefile" ]; then
    echo "release: no qiming-userland checkout found (use --userland PATH or QIMING_USERLAND)" >&2
    exit 1
fi
USERLAND="$(cd "$USERLAND" && pwd)"

for tool in tar gzip sha256sum python3; do
    command -v "$tool" >/dev/null 2>&1 || {
        echo "release: missing required tool: $tool" >&2
        exit 1
    }
done
if [ "$DO_BUILD" = 1 ]; then
    for tool in gcc ld nasm make; do
        command -v "$tool" >/dev/null 2>&1 || {
            echo "release: missing required tool: $tool" >&2
            exit 1
        }
    done
fi

mkdir -p "$OUT"
OUT="$(cd "$OUT" && pwd)"

if [ "$DO_BUILD" = 1 ]; then
    rm -rf "$OUT/build"
    make -s -C "$USERLAND"
    # Out-of-tree build with the default configuration (CONFIG_FILE points at
    # a missing file so a developer's .config cannot change the release).
    make -s -C "$KERNEL_DIR" \
        BUILD="$OUT/build" \
        CONFIG_FILE="$OUT/no.config" \
        USERLAND_DIR="$USERLAND" \
        image iso
fi

for f in qiming.iso qiming.img data.img initrd.img kernel.bin; do
    [ -f "$OUT/build/$f" ] || {
        echo "release: missing build artifact $OUT/build/$f" >&2
        exit 1
    }
done
cp "$OUT/build/qiming.iso" "$OUT/qiming-os-$VERSION.iso"
cp "$OUT/build/qiming.img" "$OUT/qiming-os-$VERSION.img"
cp "$OUT/build/data.img" "$OUT/qiming-os-$VERSION-data.img"
cp "$OUT/build/initrd.img" "$OUT/qiming-os-$VERSION-initrd.img"
cp "$OUT/build/kernel.bin" "$OUT/qiming-os-$VERSION-kernel.bin"

# Source tarballs: git archive when the tree is a git checkout (reproducible
# tarballs), otherwise a sorted/zero-timestamp tar of the working tree.
source_tar() {
    local dir="$1" prefix="$2" out="$3"
    if git -C "$dir" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
        git -C "$dir" archive --format=tar.gz --prefix="$prefix/" \
            -o "$out" HEAD
    else
        ( cd "$dir" && tar --sort=name --mtime=@0 --owner=0 --group=0 \
            --numeric-owner --exclude=./build --exclude=./.git \
            --exclude=./distro/minimal/out \
            --transform="s,^\.,$prefix," -cf - . | gzip -n > "$out" )
    fi
}
source_tar "$KERNEL_DIR" "qiming-os-$VERSION" \
    "$OUT/qiming-os-$VERSION.tar.gz"
source_tar "$USERLAND" "qiming-userland-$VERSION" \
    "$OUT/qiming-userland-$VERSION.tar.gz"

# Prebuilt userland ELFs (for distributions that do not build userland).
(
    cd "$USERLAND"
    ls build/*.elf | sort | tar --sort=name --mtime=@0 --owner=0 --group=0 \
        --numeric-owner --transform="s,^build/,qiming-userland-$VERSION/," \
        -cf - -T - | gzip -n
) > "$OUT/qiming-userland-$VERSION-bin.tar.gz"

# Release notes: the CHANGELOG section for this version (or Unreleased).
NOTES="$OUT/release-notes-$VERSION.md"
{
    echo "# QimingOS $VERSION"
    echo
    echo "Release date: $(date -u +%Y-%m-%d)"
    echo
    echo "## Changes"
    echo
    if grep -qF "## [$VERSION]" "$KERNEL_DIR/CHANGELOG.md"; then
        awk -v h="## [$VERSION]" '
            index($0, h) == 1 { f = 1 }
            f && /^## \[/ && index($0, h) != 1 { exit }
            f { print }
        ' "$KERNEL_DIR/CHANGELOG.md"
    else
        awk '
            /^## \[Unreleased\]/ { f = 1 }
            f && /^## \[/ && !/^## \[Unreleased\]/ { exit }
            f { print }
        ' "$KERNEL_DIR/CHANGELOG.md"
    fi
    echo
    echo "## Artifacts"
    echo
    echo '| File | Contents |'
    echo '| --- | --- |'
    echo "| \`qiming-os-$VERSION.iso\` | Bootable El Torito CD image |"
    echo "| \`qiming-os-$VERSION.img\` | Raw boot disk image |"
    echo "| \`qiming-os-$VERSION-data.img\` | QFS1 data disk (\`/disk\`) |"
    echo "| \`qiming-os-$VERSION-initrd.img\` | Ramfs initrd archive (QIR1) |"
    echo "| \`qiming-os-$VERSION-kernel.bin\` | Flat kernel binary |"
    echo "| \`qiming-os-$VERSION.tar.gz\` | Kernel source tarball |"
    echo "| \`qiming-userland-$VERSION.tar.gz\` | Userland source tarball |"
    echo "| \`qiming-userland-$VERSION-bin.tar.gz\` | Prebuilt userland ELFs |"
    echo "| \`SHA256SUMS\` | SHA-256 checksums (plus \`SHA256SUMS.asc\` when signed) |"
    echo
    echo "Verify with \`sha256sum -c SHA256SUMS\`; if signed,"
    echo "\`gpg --verify SHA256SUMS.asc SHA256SUMS\`."
    echo
    echo "License: GPL-2.0-only. Sources and documentation are in this"
    echo "repository; see \`docs/release.md\`."
} > "$NOTES"

# Boot the release ISO and wait for the ring-3 shell prompt.
if [ "$SMOKE" = 1 ]; then
    if command -v qemu-system-x86_64 >/dev/null 2>&1; then
        timeout 20 qemu-system-x86_64 \
            -cdrom "$OUT/qiming-os-$VERSION.iso" -boot d \
            -drive format=raw,file="$OUT/build/data.img",index=1,if=ide \
            -m "${QEMU_MEM:-2048M}" -display none -serial stdio \
            -monitor none -no-reboot < /dev/null \
            > "$OUT/smoke.log" 2>&1 || true
        if ! grep -q "ramfs mounted at / (" "$OUT/smoke.log" || \
           ! grep -q "qiming> " "$OUT/smoke.log"; then
            echo "release: ISO boot smoke test failed (see $OUT/smoke.log)" >&2
            tail -20 "$OUT/smoke.log" >&2 || true
            exit 1
        fi
        echo "release: ISO boot smoke test passed"
    else
        echo "release: qemu-system-x86_64 not found, skipping the boot smoke test"
    fi
fi

( cd "$OUT" && ls -1 | grep -v -E '^(SHA256SUMS|smoke\.log|build)$' \
    | sort | xargs sha256sum > SHA256SUMS )

if [ -n "${SIGN_KEY:-}" ]; then
    command -v gpg >/dev/null 2>&1 || {
        echo "release: SIGN_KEY is set but gpg is missing" >&2
        exit 1
    }
    gpg --batch --yes --local-user "$SIGN_KEY" --detach-sign --armor \
        -o "$OUT/SHA256SUMS.asc" "$OUT/SHA256SUMS"
    echo "release: signed SHA256SUMS.asc with key $SIGN_KEY"
else
    rm -f "$OUT/SHA256SUMS.asc"
    echo "release: SHA256SUMS is unsigned (set SIGN_KEY to sign it with gpg)"
fi

echo "release: QimingOS $VERSION artifacts in $OUT"
( cd "$OUT" && ls -l qiming-os-* qiming-userland-* SHA256SUMS* \
    release-notes-* 2>/dev/null | awk '{ printf "  %-48s %s\n", $9, $5 }' )
