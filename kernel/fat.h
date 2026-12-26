/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_FAT_H
#define QK_FAT_H

#include "types.h"

/*
 * FAT32 read-only filesystem driver (M5 slice 6.5).
 *
 * Works on any registered 512-byte block device (ata0/ata1, ahci0, usb0,
 * nvme0, vblk0) and understands 8.3 short names and sub-directories.  The
 * shell commands `fatls DEV [PATH]` and `fatcat DEV PATH` expose it; the
 * helpers are also reusable by a future VFS mount.
 */
int fat_list(const char *devname, const char *path);
int fat_read_file(const char *devname, const char *path, u8 *buf, u32 cap,
                  u32 *out_len);

#endif /* QK_FAT_H */
