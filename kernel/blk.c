/* SPDX-License-Identifier: GPL-2.0-only */
#include "blk.h"
#include "printf.h"
#include "string.h"

/* In-memory ramdisk: 128 sectors (64 KiB) backed by a static buffer. */
#define RAMDISK_SECTORS 128

static u8 ramdisk[RAMDISK_SECTORS * BLK_SECTOR_SIZE];
static struct blockdev ram0;
static struct blockdev *devs[BLK_MAX_DEVICES];
static int ndevs;

static int ram_bounds(struct blockdev *dev, u64 lba, u32 count)
{
    if (!dev || dev->sector_size != BLK_SECTOR_SIZE)
        return -1;
    if (lba > dev->sector_count || count > dev->sector_count - lba)
        return -1;
    return 0;
}

static int ram_read(struct blockdev *dev, u64 lba, u32 count, void *buf)
{
    if (ram_bounds(dev, lba, count) != 0 || !buf)
        return -1;
    memcpy(buf, ramdisk + lba * BLK_SECTOR_SIZE, (size_t)count * BLK_SECTOR_SIZE);
    return 0;
}

static int ram_write(struct blockdev *dev, u64 lba, u32 count, const void *buf)
{
    if (ram_bounds(dev, lba, count) != 0 || !buf)
        return -1;
    memcpy(ramdisk + lba * BLK_SECTOR_SIZE, buf, (size_t)count * BLK_SECTOR_SIZE);
    return 0;
}

void blk_register(struct blockdev *dev)
{
    if (ndevs < BLK_MAX_DEVICES)
        devs[ndevs++] = dev;
}

struct blockdev *blk_find(const char *name)
{
    if (!name)
        return NULL;
    for (int i = 0; i < ndevs; i++) {
        if (strcmp(devs[i]->name, name) == 0)
            return devs[i];
    }
    return NULL;
}

struct blockdev *blk_get(int index)
{
    if (index < 0 || index >= ndevs)
        return NULL;
    return devs[index];
}

int blk_device_count(void)
{
    return ndevs;
}

int blk_read(struct blockdev *dev, u64 lba, u32 count, void *buf)
{
    if (!dev || !dev->read)
        return -1;
    return dev->read(dev, lba, count, buf);
}

int blk_write(struct blockdev *dev, u64 lba, u32 count, const void *buf)
{
    if (!dev || !dev->write)
        return -1;
    return dev->write(dev, lba, count, buf);
}

void blk_init(void)
{
    memset(&ram0, 0, sizeof(ram0));
    strcpy(ram0.name, "ram0");
    ram0.sector_size = BLK_SECTOR_SIZE;
    ram0.sector_count = RAMDISK_SECTORS;
    ram0.read = ram_read;
    ram0.write = ram_write;
    blk_register(&ram0);

    ata_probe();
    ahci_probe();
    nvme_probe();
    virtio_blk_probe();

    kprintf("[ ok ] block: %d devices:", ndevs);
    for (int i = 0; i < ndevs; i++)
        kprintf(" %s (%llu sectors)", devs[i]->name, devs[i]->sector_count);
    kprintf("\n");
}
