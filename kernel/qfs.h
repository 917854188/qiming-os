/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_QFS_H
#define QK_QFS_H

#include "types.h"

/*
 * QFS1 -- the Qiming File System, version 1 (M3 slice: persistent disk
 * filesystem).
 *
 * Layout on a 512-byte-sector block device (all integers little-endian):
 *
 *   LBA 0        superblock (one sector)
 *                  offset  0: magic "QFS1" (4 bytes)
 *                  offset  4: u32 version (= 1)
 *                  offset  8: u32 block_size (= 512)
 *                  offset 12: u32 total_blocks
 *                  offset 16: u32 table_lba (= 1)
 *                  offset 20: u32 table_entries (= 64)
 *                  offset 24: u32 data_lba (= 9)
 *                  offset 28: u32 flags (= 0)
 *   LBA 1..8     file table: 64 entries x 64 bytes
 *                  char name[32]   NUL-padded, empty name = unused entry
 *                  u32  size       file size in bytes
 *                  u32  start      first data block (absolute LBA)
 *                  u32  blocks     allocated contiguous data blocks
 *                  u32  used       1 when the entry is in use
 *                  u16  mode       permission bits (0 = default 0644)
 *                  u16  uid        owner user id
 *                  u16  gid        owner group id
 *                  u16  pad
 *                  u8   reserved[8]
 *   LBA 9..      data area: files are stored in contiguous runs of sectors
 *
 * The kernel keeps the table in memory and writes it back synchronously on
 * every change; file data is written with ATA PIO and flushed.  The
 * filesystem is flat (no subdirectories) and is mounted at /disk.
 */

#define QFS_MAGIC "QFS1"
#define QFS_VERSION 1u
#define QFS_BLOCK_SIZE 512u
#define QFS_ENTRY_COUNT 64u
#define QFS_NAME_MAX 32u
#define QFS_ENTRY_BYTES 64u
#define QFS_TABLE_LBA 1u
#define QFS_DATA_LBA 9u
#define QFS_TABLE_SECTORS ((QFS_ENTRY_COUNT * QFS_ENTRY_BYTES) / QFS_BLOCK_SIZE)
#define QFS_MAX_FILE_SIZE (64u * 1024u)

struct blockdev;

/* Probe the block devices for a QFS1 filesystem and mount the first one at
 * /disk.  Prints a status line.  Returns true when a filesystem was mounted. */
bool qfs_init(void);

/* Mount `dev` at /disk (fails if one is already mounted or the superblock is
 * invalid).  Returns true on success. */
bool qfs_mount_dev(struct blockdev *dev);

/* Format `dev` as an empty QFS1 filesystem.  Returns 0 on success. */
int qfs_mkfs(struct blockdev *dev);

bool qfs_mounted(void);
const char *qfs_dev_name(void);
u32 qfs_file_count(void);
u64 qfs_free_bytes(void);

/* Backend operations used by the VFS for nodes under /disk.  All return 0 on
 * success, -1 on failure. */
int qfs_file_create(const char *name);
int qfs_file_store(const char *name, const u8 *data, u64 size);
int qfs_file_truncate(const char *name);
int qfs_file_remove(const char *name);
int qfs_file_rename(const char *old_name, const char *new_name);
int qfs_file_set_attr(const char *name, u16 mode, u16 uid, u16 gid);

#endif /* QK_QFS_H */
