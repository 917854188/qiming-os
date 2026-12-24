#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Convert a binary PPM (P6) image to PNG using only the standard library."""
import struct
import sys
import zlib


def read_ppm(path):
    with open(path, "rb") as f:
        data = f.read()
    # Parse the P6 header: magic, width, height, maxval (whitespace/comment separated)
    idx = 0
    tokens = []
    while len(tokens) < 4:
        while data[idx:idx + 1] in b" \t\r\n":
            idx += 1
        if data[idx:idx + 1] == b"#":
            while data[idx:idx + 1] != b"\n":
                idx += 1
            continue
        start = idx
        while data[idx:idx + 1] not in b" \t\r\n":
            idx += 1
        tokens.append(data[start:idx])
    idx += 1  # single whitespace after maxval
    if tokens[0] != b"P6":
        raise ValueError("not a binary PPM (P6)")
    width, height, maxval = int(tokens[1]), int(tokens[2]), int(tokens[3])
    if maxval != 255:
        raise ValueError("unsupported maxval %d" % maxval)
    pixels = data[idx:idx + width * height * 3]
    if len(pixels) != width * height * 3:
        raise ValueError("truncated pixel data")
    return width, height, pixels


def png_chunk(tag, payload):
    return (struct.pack(">I", len(payload)) + tag + payload +
            struct.pack(">I", zlib.crc32(tag + payload) & 0xFFFFFFFF))


def write_png(path, width, height, pixels):
    raw = bytearray()
    stride = width * 3
    for y in range(height):
        raw.append(0)  # filter type: none
        raw.extend(pixels[y * stride:(y + 1) * stride])
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    png = (b"\x89PNG\r\n\x1a\n" +
           png_chunk(b"IHDR", ihdr) +
           png_chunk(b"IDAT", zlib.compress(bytes(raw), 9)) +
           png_chunk(b"IEND", b""))
    with open(path, "wb") as f:
        f.write(png)


def main():
    if len(sys.argv) != 3:
        sys.exit("usage: ppm2png.py INPUT.ppm OUTPUT.png")
    w, h, px = read_ppm(sys.argv[1])
    write_png(sys.argv[2], w, h, px)
    print("wrote %s (%dx%d)" % (sys.argv[2], w, h))


if __name__ == "__main__":
    main()
