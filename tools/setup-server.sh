#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-only
# Install the QimingOS development toolchain on a Debian/Ubuntu server.
# Usage: sh tools/setup-server.sh
set -eu

if [ "$(id -u)" -ne 0 ]; then
    SUDO="sudo"
else
    SUDO=""
fi

$SUDO apt-get update
$SUDO apt-get install -y --no-install-recommends \
    build-essential nasm binutils qemu-system-x86 python3 git ca-certificates \
    e2fsprogs dosfstools mtools xorriso genisoimage grub-pc-bin grub-common \
    gdb-multiarch curl wget less file

echo "--- tool versions ---"
nasm -v
gcc --version | head -1
ld --version | head -1
python3 --version
qemu-system-x86_64 --version | head -1
echo "QimingOS toolchain ready. In the repo: make && make test"
