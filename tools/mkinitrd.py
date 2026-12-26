#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Pack a directory tree into a QimingOS initrd (QIR1 archive).

Format (all integers little-endian), parsed by kernel/vfs.c:
    header: magic "QIR1", u32 version (= 1), u32 entry_count
    entry : u32 name_len, u32 data_len, name (no leading '/'), data

Directories are implicit in the entry names (e.g. "sbin/init" creates /sbin).
Entries are written in sorted path order so builds are reproducible.

The archive is then compressed as an LZ4 block and wrapped in a small header
so the embedded initrd in the kernel stays small:

    header: magic "QILZ", u32 unpacked_len, u32 compressed_len
    body  : LZ4 block (raw_len bytes when unpacked)

kernel/vfs.c detects "QILZ", decompresses into a heap buffer and parses the
resulting QIR1 archive.  If compression does not shrink the archive the plain
"QIR1" blob is written instead, so both forms are valid initrds.

Usage: mkinitrd.py OUTPUT ROOTDIR [OVERLAYDIR]

When OVERLAYDIR is given its files are merged into ROOTDIR's tree; an
overlay file with the same relative path replaces the root file.
"""
import os
import struct
import sys

MAGIC_RAW = b"QIR1"
MAGIC_PACKED = b"QILZ"


def collect(root):
    files = {}
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames.sort()
        for fn in sorted(filenames):
            full = os.path.join(dirpath, fn)
            rel = os.path.relpath(full, root).replace(os.sep, "/")
            with open(full, "rb") as f:
                files[rel] = f.read()
    return files


def lz4_compress_block(src):
    """Compress bytes with the LZ4 block format (no frame, no checksum)."""
    n = len(src)
    out = bytearray()
    if n >= 13:
        htab = {}
        anchor = 0
        i = 0
        limit = n - 12
        while i <= limit:
            key = src[i:i + 4]
            ref = htab.get(key, -1)
            htab[key] = i
            if ref >= 0 and i - ref <= 65535:
                maxlen = n - 5 - i
                mlen = 4
                while mlen < maxlen and src[ref + mlen] == src[i + mlen]:
                    mlen += 1
                if mlen >= 4:
                    litlen = i - anchor
                    out.append((min(litlen, 15) << 4) | min(mlen - 4, 15))
                    if litlen >= 15:
                        left = litlen - 15
                        while left >= 255:
                            out.append(255)
                            left -= 255
                        out.append(left)
                    out += src[anchor:i]
                    off = i - ref
                    out.append(off & 0xFF)
                    out.append((off >> 8) & 0xFF)
                    if mlen - 4 >= 15:
                        left = mlen - 4 - 15
                        while left >= 255:
                            out.append(255)
                            left -= 255
                        out.append(left)
                    end = i + mlen
                    for j in range(i + 1, min(end, limit + 1)):
                        htab[src[j:j + 4]] = j
                    i = end
                    anchor = i
                    continue
            i += 1
    litlen = n - anchor
    out.append(min(litlen, 15) << 4)
    if litlen >= 15:
        left = litlen - 15
        while left >= 255:
            out.append(255)
            left -= 255
        out.append(left)
    out += src[anchor:]
    return bytes(out)


def lz4_decompress_block(src, raw_len):
    """Reference decoder mirroring kernel/vfs.c (used to verify the output)."""
    out = bytearray()
    i = 0
    n = len(src)
    while i < n:
        token = src[i]
        i += 1
        lit = token >> 4
        if lit == 15:
            while True:
                b = src[i]
                i += 1
                lit += b
                if b != 255:
                    break
        if i + lit > n:
            raise ValueError("literal overflow")
        out += src[i:i + lit]
        i += lit
        if i >= n:
            break
        if i + 2 > n:
            raise ValueError("short offset")
        off = src[i] | (src[i + 1] << 8)
        i += 2
        if off == 0 or off > len(out):
            raise ValueError("bad offset")
        mlen = (token & 15) + 4
        if (token & 15) == 15:
            while True:
                b = src[i]
                i += 1
                mlen += b
                if b != 255:
                    break
        for _ in range(mlen):
            out.append(out[-off])
    if len(out) != raw_len:
        raise ValueError("length mismatch %d != %d" % (len(out), raw_len))
    return bytes(out)


def pack(blob):
    """Return (packed_or_raw_blob, compressed_size_or_None)."""
    comp = lz4_compress_block(blob)
    if len(comp) < len(blob):
        if lz4_decompress_block(comp, len(blob)) != blob:
            raise SystemExit("mkinitrd.py: internal LZ4 round-trip failed")
        return struct.pack("<4sII", MAGIC_PACKED, len(blob), len(comp)) + comp, len(comp)
    return blob, None


def main():
    if len(sys.argv) not in (3, 4):
        sys.exit("usage: mkinitrd.py OUTPUT ROOTDIR [OVERLAYDIR]")
    out, root = sys.argv[1], sys.argv[2]
    overlay = sys.argv[3] if len(sys.argv) == 4 else ""

    files = collect(root)
    overlay_count = 0
    if overlay:
        over = collect(overlay)
        overlay_count = len(over)
        files.update(over)
    entries = sorted(files.items(), key=lambda e: e[0])

    blob = bytearray(struct.pack("<4sII", b"QIR1", 1, len(entries)))
    for rel, data in entries:
        name = rel.encode("utf-8")
        blob += struct.pack("<II", len(name), len(data)) + name + data

    packed_blob, comp_len = pack(bytes(blob))

    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    with open(out, "wb") as f:
        f.write(packed_blob)

    print("initrd:  %s (%d bytes, %d files)" % (out, len(packed_blob), len(entries)))
    if comp_len is not None:
        print("packed:  %d bytes -> %d bytes (LZ4 block, %d%% of original)" %
              (len(blob), comp_len, 100 * len(packed_blob) // max(1, len(blob))))
    if overlay:
        print("overlay: %d files merged from %s" % (overlay_count, overlay))
    for rel, data in entries:
        print("         /%s (%d bytes)" % (rel, len(data)))


if __name__ == "__main__":
    main()
