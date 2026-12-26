/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_BLK_H
#define QK_BLK_H

#include "types.h"

/*
 * Block device layer.
 *
 * A block device is addressed in fixed-size sectors (512 bytes for every
 * device we support). Drivers register a struct blockdev with synchronous
 * read/write callbacks; the layer keeps a small registry that filesystems
 * and the shell can enumerate. Two drivers exist: an in-memory ramdisk
 * ("ram0", 128 sectors) and an ATA PIO driver for the QEMU/PC IDE controller
 * ("ata0".."ata3").
 */

#define BLK_MAX_DEVICES 8
#define BLK_SECTOR_SIZE 512

struct blockdev {
    char name[16];
    u32 sector_size;
    u64 sector_count;
    int (*read)(struct blockdev *dev, u64 lba, u32 count, void *buf);
    int (*write)(struct blockdev *dev, u64 lba, u32 count, const void *buf);
    void *priv;
};

/* Register the ramdisk and probe ATA devices; prints one summary line. */
void blk_init(void);
void blk_register(struct blockdev *dev);

struct blockdev *blk_find(const char *name);
struct blockdev *blk_get(int index);
int blk_device_count(void);

int blk_read(struct blockdev *dev, u64 lba, u32 count, void *buf);
int blk_write(struct blockdev *dev, u64 lba, u32 count, const void *buf);

/* Probe the legacy ATA PIO controller and register attached hard disks. */
void ata_probe(void);

/* Probe the AHCI controller and register attached SATA disks ("ahci0"..). */
void ahci_probe(void);

/* Probe the NVMe controller and register its first namespace ("nvme0"). */
void nvme_probe(void);

/* Probe a legacy virtio-blk device and register it ("vblk0"). */
void virtio_blk_probe(void);

#endif /* QK_BLK_H */
