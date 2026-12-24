#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Assemble a bootable QimingOS raw disk image.

Layout (512-byte sectors):
    0            stage1.bin (exactly 512 bytes)
    1..40        stage2.bin (<= 20480 bytes)
    64           QMKB header: magic "QMKB", version u32, kernel_sectors u32,
                 kernel_size u64 (little-endian, 20 bytes)
    65..         kernel.bin, padded to whole sectors

Usage: mkimage.py OUTPUT STAGE1 STAGE2 KERNEL
"""
import os
import struct
import sys

SECTOR = 512
STAGE2_SECTORS = 40
HEADER_LBA = 64
KERNEL_LBA = 65
MAX_STAGE2 = STAGE2_SECTORS * SECTOR
MAX_KERNEL = 1024 * 1024  # 512 KiB is the boot bounce limit; 1 MiB is a hard cap


def read(path):
    with open(path, "rb") as f:
        return f.read()


def main():
    if len(sys.argv) != 5:
        sys.exit("usage: mkimage.py OUTPUT STAGE1 STAGE2 KERNEL")
    out, stage1_path, stage2_path, kernel_path = sys.argv[1:5]

    stage1 = read(stage1_path)
    stage2 = read(stage2_path)
    kernel = read(kernel_path)

    if len(stage1) != SECTOR:
        sys.exit(f"stage1 must be exactly {SECTOR} bytes, got {len(stage1)}")
    if len(stage2) > MAX_STAGE2:
        sys.exit(f"stage2 too large: {len(stage2)} > {MAX_STAGE2}")
    if len(kernel) > 512 * 1024:
        sys.exit(f"kernel too large for the 512 KiB boot bounce buffer: {len(kernel)}")

    kernel_sectors = (len(kernel) + SECTOR - 1) // SECTOR
    header = struct.pack("<4sIIQ", b"QMKB", 1, kernel_sectors, len(kernel))

    image_size = (KERNEL_LBA + kernel_sectors) * SECTOR
    image = bytearray(image_size)
    image[0:SECTOR] = stage1
    image[SECTOR:SECTOR + len(stage2)] = stage2
    image[HEADER_LBA * SECTOR:HEADER_LBA * SECTOR + len(header)] = header
    image[KERNEL_LBA * SECTOR:KERNEL_LBA * SECTOR + len(kernel)] = kernel

    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    with open(out, "wb") as f:
        f.write(image)

    print(f"image:   {out} ({image_size // 1024} KiB, {image_size // SECTOR} sectors)")
    print(f"stage1:  {len(stage1)} bytes @ LBA 0")
    print(f"stage2:  {len(stage2)} bytes @ LBA 1 ({len(stage2) // SECTOR + 1} sectors)")
    print(f"kernel:  {len(kernel)} bytes ({kernel_sectors} sectors) @ LBA {KERNEL_LBA}")
    print(f"header:  QMKB v1 @ LBA {HEADER_LBA}, kernel_sectors={kernel_sectors}, kernel_size={len(kernel)}")


if __name__ == "__main__":
    main()
