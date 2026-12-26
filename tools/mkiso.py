#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Wrap the QimingOS raw disk image in a bootable El Torito CD image.

The ISO uses an ISO 9660 primary volume descriptor with an El Torito
no-emulation boot entry whose boot image is the full 512-byte-sector
qiming.img produced by tools/mkimage.py. SeaBIOS loads that whole image at
0x7C00 and jumps to its first sector (stage 1); because a no-emulation entry
has no INT 13h drive, stage 1 detects the memory-loaded image and relocates
stage 2 from 0x7E00 (see boot/stage1.asm and boot/stage2.asm).

ISO layout (2048-byte sectors):
    0..15   system area (zeros)
    16      primary volume descriptor
    17      boot record volume descriptor (El Torito)
    18      volume descriptor set terminator
    19      El Torito boot catalog
    20      L path table
    21      M path table (empty)
    22      root directory (".", "..")
    23..    boot image (qiming.img, padded to whole 2048-byte sectors)

Usage: mkiso.py OUTPUT IMAGE
"""
import os
import struct
import sys

CD_SECTOR = 2048
BOOT_LBA = 23
# El Torito boot catalog fields: initial/default entry at offset 32.
CAT_ENTRY = 32


def both16(value):
    return struct.pack("<H", value) + struct.pack(">H", value)


def both32(value):
    return struct.pack("<I", value) + struct.pack(">I", value)


def main():
    if len(sys.argv) != 3:
        sys.exit("usage: mkiso.py OUTPUT IMAGE")
    out_path, img_path = sys.argv[1], sys.argv[2]

    with open(img_path, "rb") as f:
        img = f.read()
    padded = img + b"\x00" * ((CD_SECTOR - len(img) % CD_SECTOR) % CD_SECTOR)
    img_cd_sectors = len(padded) // CD_SECTOR

    # El Torito sector_count is in 512-byte units. SeaBIOS rounds it up to
    # whole 2048-byte CD sectors and loads that many at the boot segment; pass
    # the full image size so the kernel header and body come along too.
    count512 = (len(img) + 511) // 512
    if count512 > 0xFFFF:
        sys.exit(f"boot image too large for El Torito: {count512} sectors")

    pvd = bytearray(CD_SECTOR)
    pvd[0] = 1
    pvd[1:6] = b"CD001"
    pvd[6] = 1
    pvd[8:40] = b"QIMINGOS".ljust(32, b" ")       # system identifier
    pvd[40:72] = b"QIMINGOS".ljust(32, b" ")      # volume identifier
    total_cd_sectors = BOOT_LBA + img_cd_sectors
    pvd[80:88] = both32(total_cd_sectors)         # volume space size
    pvd[120:124] = both16(1)                      # volume set size
    pvd[124:128] = both16(1)                      # volume sequence number
    pvd[128:132] = both16(CD_SECTOR)              # logical block size
    pvd[132:140] = both32(10)                     # path table size
    pvd[140:144] = struct.pack("<I", 20)          # L path table LBA
    pvd[148:152] = struct.pack("<I", 21)          # M path table LBA
    root = bytearray(34)
    root[0] = 34
    root[2:10] = both32(22)                       # root directory extent
    root[10:18] = both32(CD_SECTOR)               # root directory size
    root[25] = 2                                  # flags: directory
    root[28:32] = both16(1)                       # volume sequence number
    root[32] = 1                                  # name length
    root[33] = 0                                  # name "\0"
    pvd[156:190] = bytes(root)
    pvd[190:318] = b" " * 128                     # publisher
    pvd[318:446] = b" " * 128                     # data preparer
    pvd[446:574] = b" " * 128                     # application
    pvd[574:702] = b" " * 128                     # copyright file id
    pvd[813:830] = b"2026122600000000\x00"        # creation date
    pvd[830:847] = b"2026122600000000\x00"        # modification date
    pvd[847:864] = b"0000000000000000\x00"        # expiration date
    pvd[864:881] = b"0000000000000000\x00"        # effective date
    pvd[881] = 1                                  # file structure version
    assert len(pvd) == CD_SECTOR

    # Boot record volume descriptor (El Torito).
    br = bytearray(CD_SECTOR)
    br[0] = 0
    br[1:6] = b"CD001"
    br[6] = 1
    br[7:39] = b"EL TORITO SPECIFICATION".ljust(32, b"\x00")
    br[71:75] = struct.pack("<I", 19)             # boot catalog LBA

    # Volume descriptor set terminator.
    term = bytearray(CD_SECTOR)
    term[0] = 255
    term[1:6] = b"CD001"
    term[6] = 1

    # Boot catalog: validation entry (32 bytes), initial/default entry,
    # section header entry, section terminator.
    cat = bytearray(CD_SECTOR)
    cat[0] = 1                                    # header id
    cat[1] = 0                                    # platform: 80x86
    cat[4:12] = b"QIMINGOS"                       # id string
    cat[30] = 0x55
    cat[31] = 0xAA
    checksum = sum(struct.unpack("<16H", bytes(cat[0:32]))) & 0xFFFF
    cat[28:30] = struct.pack("<H", (-checksum) & 0xFFFF)
    e = CAT_ENTRY
    cat[e + 0] = 0x88                             # bootable
    cat[e + 1] = 0x00                             # media: no emulation
    cat[e + 2:e + 4] = struct.pack("<H", 0x07C0)  # load segment 0x7C00/16
    cat[e + 4] = 0                                # system type
    cat[e + 5] = 0
    cat[e + 6:e + 8] = struct.pack("<H", count512)
    cat[e + 8:e + 12] = struct.pack("<I", BOOT_LBA)
    cat[64] = 0x91                                # section header entry
    cat[65] = 0
    cat[66:68] = struct.pack("<H", 1)             # one entry follows
    cat[68:72] = b"\x00\x00\x00\x00"
    cat[72:80] = b"QIMINGOS"
    cat[96] = 0x91                                # section terminator
    cat[97] = 0
    cat[98:100] = struct.pack("<H", 0)
    cat[100:104] = b"\x00\x00\x00\x00"
    cat[104:112] = b"QIMINGOS"

    def dirrec(name, extent, size, flags):
        rec = bytearray(34 + len(name))
        rec[0] = len(rec)
        rec[2:10] = both32(extent)
        rec[10:18] = both32(size)
        rec[25] = flags
        rec[28:32] = both16(1)
        rec[32] = len(name)
        rec[33:33 + len(name)] = name
        return bytes(rec)

    rootdir = bytearray(CD_SECTOR)
    r1 = dirrec(b"\x00", 22, CD_SECTOR, 2)        # "."
    r2 = dirrec(b"\x01", 22, CD_SECTOR, 2)        # ".."
    rootdir[0:len(r1)] = r1
    rootdir[len(r1):len(r1) + len(r2)] = r2

    pt = bytearray(CD_SECTOR)
    pt[0] = 1                                     # root directory id
    pt[2:6] = struct.pack("<I", 22)               # root extent LBA
    pt[6:8] = struct.pack("<H", 1)                # parent directory number
    pt[8] = 0                                     # root name
    pt[9] = 0                                     # padding
    pt[10:12] = struct.pack("<H", 1)

    out = bytearray(CD_SECTOR * 16)
    out += pvd + br + term + cat + pt + bytes(CD_SECTOR) + rootdir
    assert len(out) == CD_SECTOR * BOOT_LBA, len(out)
    out += padded

    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(out)

    print(f"iso:     {out_path} ({len(out) // 1024} KiB, {len(out) // CD_SECTOR} CD sectors)")
    print(f"boot:    El Torito no-emulation, boot image {img_cd_sectors} CD sectors "
          f"@ LBA {BOOT_LBA} (sector_count={count512}, load segment 0x07C0)")


if __name__ == "__main__":
    main()
