#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Pack a directory tree into a QimingOS initrd (QIR1 archive).

Format (all integers little-endian), parsed by kernel/vfs.c:
    header: magic "QIR1", u32 version (= 1), u32 entry_count
    entry : u32 name_len, u32 data_len, name (no leading '/'), data

Directories are implicit in the entry names (e.g. "sbin/init" creates /sbin).
Entries are written in sorted path order so builds are reproducible.

Usage: mkinitrd.py OUTPUT ROOTDIR
"""
import os
import struct
import sys


def main():
    if len(sys.argv) != 3:
        sys.exit("usage: mkinitrd.py OUTPUT ROOTDIR")
    out, root = sys.argv[1], sys.argv[2]

    entries = []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames.sort()
        for fn in sorted(filenames):
            full = os.path.join(dirpath, fn)
            rel = os.path.relpath(full, root).replace(os.sep, "/")
            with open(full, "rb") as f:
                entries.append((rel, f.read()))
    entries.sort(key=lambda e: e[0])

    blob = bytearray(struct.pack("<4sII", b"QIR1", 1, len(entries)))
    for rel, data in entries:
        name = rel.encode("utf-8")
        blob += struct.pack("<II", len(name), len(data)) + name + data

    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    with open(out, "wb") as f:
        f.write(blob)

    print("initrd:  %s (%d bytes, %d files)" % (out, len(blob), len(entries)))
    for rel, data in entries:
        print("         /%s (%d bytes)" % (rel, len(data)))


if __name__ == "__main__":
    main()
