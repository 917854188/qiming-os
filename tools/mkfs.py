#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Create an empty QFS1 filesystem image (see kernel/qfs.h for the layout).

Usage: mkfs.py OUT [SIZE_KIB]

The image is a raw disk with a QFS1 superblock in LBA 0, an all-zero file
table in LBA 1..8 and zeroed data blocks from LBA 9 to the end.  The kernel
mounts it at /disk and keeps the files there across reboots.
"""
import struct
import sys

BLOCK = 512
TABLE_LBA = 1
DATA_LBA = 9
ENTRIES = 64
ENTRY_BYTES = 64
MIN_BLOCKS = DATA_LBA + 16


def main(argv):
    if len(argv) < 2:
        sys.stderr.write("usage: mkfs.py OUT [SIZE_KIB]\n")
        return 2
    out = argv[1]
    size_kib = int(argv[2], 0) if len(argv) > 2 else 512
    total_blocks = max(MIN_BLOCKS, (size_kib * 1024) // BLOCK)
    payload = total_blocks * BLOCK

    superblock = struct.pack(
        "<4sIIIIIII",
        b"QFS1",
        1,               # version
        BLOCK,           # block size
        total_blocks,    # total blocks on the device
        TABLE_LBA,       # file table LBA
        ENTRIES,         # table entries
        DATA_LBA,        # first data block
        0,               # flags
    )
    superblock = superblock.ljust(BLOCK, b"\0")

    table = b"\0" * (ENTRIES * ENTRY_BYTES)
    assert len(table) == (DATA_LBA - TABLE_LBA) * BLOCK

    with open(out, "wb") as f:
        f.write(superblock)
        f.write(table)
        f.truncate(payload)

    sys.stdout.write(
        "mkfs: %s: QFS1, %d blocks (%d KiB total, %d KiB data)\n"
        % (out, total_blocks, total_blocks // 2, (total_blocks - DATA_LBA) // 2)
    )
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
