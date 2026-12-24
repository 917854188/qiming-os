/* SPDX-License-Identifier: GPL-2.0-only */
#include "blk.h"
#include "io.h"
#include "printf.h"
#include "string.h"

/*
 * Minimal ATA PIO driver for the legacy IDE controller (polled, no IRQs).
 *
 * Only 28-bit LBA hard disks are supported (up to 128 GiB), one sector per
 * command. ATAPI devices (CD-ROMs) are ignored. The driver is enough to read
 * and write the raw disk image attached to QEMU's default IDE controller,
 * which is what the block layer tests exercise.
 *
 * The PIO protocol is timing sensitive: after selecting the drive or issuing
 * a command the controller needs roughly 400 ns (four reads of the alternate
 * status register) before its status bits are meaningful, and a sector
 * write is not finished until BSY drops after the data words have been
 * transferred. Every sector transfer and the final FLUSH CACHE are retried
 * after a software reset so a transient busy/error condition cannot corrupt a
 * write or leave the in-memory filesystem table out of step with the disk.
 */

#define ATA_REG_DATA    0
#define ATA_REG_ERR     1
#define ATA_REG_SECCNT  2
#define ATA_REG_LBA0    3
#define ATA_REG_LBA1    4
#define ATA_REG_LBA2    5
#define ATA_REG_HDDEV   6
#define ATA_REG_STATUS  7
#define ATA_REG_CMD     7

/* Alternate status / device control register: base + 0x206 on both
 * channels (0x3F6 primary, 0x376 secondary).  Reading it does not clear
 * the interrupt request and takes about 100 ns per access. */
#define ATA_REG_ALT     (0x206)

#define ATA_SR_BSY 0x80
#define ATA_SR_DRDY 0x40
#define ATA_SR_DF  0x20
#define ATA_SR_DRQ 0x08
#define ATA_SR_ERR 0x01

#define ATA_CTRL_SRST 0x04

#define ATA_CMD_READ  0x20
#define ATA_CMD_WRITE 0x30
#define ATA_CMD_FLUSH 0xE7
#define ATA_CMD_IDENTIFY 0xEC

#define ATA_MAX_LBA28 0x10000000ULL

struct ata_info {
    u16 io;
    u8 slave;
};

static struct blockdev ata_devs[4];
static struct ata_info ata_infos[4];

static void ata_delay(u16 io)
{
    for (int i = 0; i < 4; i++)
        (void)inb((u16)(io + ATA_REG_ALT));
}

static int ata_wait(u16 io, int want_drq)
{
    for (int i = 0; i < 1000000; i++) {
        u8 st = inb((u16)(io + ATA_REG_STATUS));
        if (st & ATA_SR_BSY)
            continue;
        if (st & (ATA_SR_ERR | ATA_SR_DF))
            return -1;
        if (!want_drq)
            return 0;
        if (st & ATA_SR_DRQ)
            return 0;
    }
    return -1;
}

static void ata_soft_reset(u16 io, u8 slave)
{
    outb((u16)(io + ATA_REG_ALT), ATA_CTRL_SRST);
    ata_delay(io);
    ata_delay(io);
    outb((u16)(io + ATA_REG_ALT), 0);
    ata_delay(io);
    ata_delay(io);
    for (int i = 0; i < 1000000; i++) {
        u8 st = inb((u16)(io + ATA_REG_STATUS));
        if (!(st & ATA_SR_BSY))
            break;
    }
    outb((u16)(io + ATA_REG_HDDEV), (u8)(0xA0 | (slave ? 0x10 : 0)));
    ata_delay(io);
}

static int ata_identify(u16 io, u8 slave, u64 *sectors_out, char *model_out)
{
    outb((u16)(io + ATA_REG_HDDEV), (u8)(0xA0 | (slave ? 0x10 : 0)));
    ata_delay(io);
    outb((u16)(io + ATA_REG_SECCNT), 0);
    outb((u16)(io + ATA_REG_LBA0), 0);
    outb((u16)(io + ATA_REG_LBA1), 0);
    outb((u16)(io + ATA_REG_LBA2), 0);
    outb((u16)(io + ATA_REG_CMD), ATA_CMD_IDENTIFY);
    ata_delay(io);

    u8 st = inb((u16)(io + ATA_REG_STATUS));
    if (st == 0 || st == 0xFF)
        return -1; /* no drive on this select */
    if (ata_wait(io, 0) != 0)
        return -1;
    /* Non-zero LBA1/LBA2 after IDENTIFY means ATAPI (e.g. a CD-ROM). */
    if (inb((u16)(io + ATA_REG_LBA1)) != 0 || inb((u16)(io + ATA_REG_LBA2)) != 0)
        return -1;
    if (ata_wait(io, 1) != 0)
        return -1;

    u16 id[256];
    for (int i = 0; i < 256; i++)
        id[i] = inw(io);
    u32 lba28 = (u32)id[60] | ((u32)id[61] << 16);
    if (lba28 == 0)
        return -1;
    *sectors_out = lba28;
    for (int i = 0; i < 20; i++) {
        model_out[i * 2] = (char)(id[27 + i] >> 8);
        model_out[i * 2 + 1] = (char)(id[27 + i] & 0xFF);
    }
    model_out[40] = '\0';
    for (int i = 39; i >= 0 && (model_out[i] == ' ' || model_out[i] == '\0'); i--)
        model_out[i] = '\0';
    return 0;
}

static int ata_rw(struct blockdev *dev, u64 lba, u32 count, void *buf, int write)
{
    struct ata_info *info = (struct ata_info *)dev->priv;
    if (!info || !buf)
        return -1;
    if (count == 0)
        return 0;
    if (lba >= dev->sector_count || count > dev->sector_count - lba)
        return -1;
    if (lba + count > ATA_MAX_LBA28)
        return -1;

    u16 io = info->io;
    u8 *p = (u8 *)buf;
    for (u32 i = 0; i < count; i++) {
        u64 cur = lba + i;
        int ok = 0;
        for (int attempt = 0; attempt < 4 && !ok; attempt++) {
            if (attempt)
                ata_soft_reset(io, info->slave);
            if (ata_wait(io, 0) != 0)
                continue;
            outb((u16)(io + ATA_REG_HDDEV),
                 (u8)(0xE0 | (info->slave ? 0x10 : 0) | ((cur >> 24) & 0x0F)));
            ata_delay(io);
            outb((u16)(io + ATA_REG_SECCNT), 1);
            outb((u16)(io + ATA_REG_LBA0), (u8)cur);
            outb((u16)(io + ATA_REG_LBA1), (u8)(cur >> 8));
            outb((u16)(io + ATA_REG_LBA2), (u8)(cur >> 16));
            outb((u16)(io + ATA_REG_CMD), write ? ATA_CMD_WRITE : ATA_CMD_READ);
            ata_delay(io);
            if (ata_wait(io, 1) != 0)
                continue;
            if (write) {
                for (int w = 0; w < 256; w++)
                    outw(io, (u16)(p[w * 2] | ((u16)p[w * 2 + 1] << 8)));
                /* Wait for the drive to finish programming the sector. */
                ata_delay(io);
                if (ata_wait(io, 0) != 0)
                    continue;
            } else {
                for (int w = 0; w < 256; w++) {
                    u16 v = inw(io);
                    p[w * 2] = (u8)v;
                    p[w * 2 + 1] = (u8)(v >> 8);
                }
                ata_delay(io);
            }
            ok = 1;
        }
        if (!ok)
            return -1;
        p += BLK_SECTOR_SIZE;
    }
    if (write) {
        int ok = 0;
        for (int attempt = 0; attempt < 4 && !ok; attempt++) {
            if (attempt)
                ata_soft_reset(io, info->slave);
            if (ata_wait(io, 0) != 0)
                continue;
            outb((u16)(io + ATA_REG_CMD), ATA_CMD_FLUSH);
            ata_delay(io);
            if (ata_wait(io, 0) == 0)
                ok = 1;
        }
        if (!ok)
            return -1;
    }
    return 0;
}

static int ata_read(struct blockdev *dev, u64 lba, u32 count, void *buf)
{
    return ata_rw(dev, lba, count, buf, 0);
}

static int ata_write(struct blockdev *dev, u64 lba, u32 count, const void *buf)
{
    return ata_rw(dev, lba, count, (void *)buf, 1);
}

void ata_probe(void)
{
    static const u16 channels[2] = { 0x1F0, 0x170 };
    int idx = 0;

    for (int ch = 0; ch < 2; ch++) {
        for (int sl = 0; sl < 2; sl++) {
            u64 sectors = 0;
            char model[41];
            if (idx >= 4)
                return;
            if (ata_identify(channels[ch], (u8)sl, &sectors, model) != 0) {
                idx++;
                continue;
            }
            struct ata_info *info = &ata_infos[idx];
            info->io = channels[ch];
            info->slave = (u8)sl;

            struct blockdev *d = &ata_devs[idx];
            memset(d, 0, sizeof(*d));
            ksnprintf(d->name, sizeof(d->name), "ata%d", idx);
            d->sector_size = BLK_SECTOR_SIZE;
            d->sector_count = sectors;
            d->read = ata_read;
            d->write = ata_write;
            d->priv = info;
            blk_register(d);
            kprintf("[blk] %s: %s (%llu sectors)\n", d->name, model, sectors);
            idx++;
        }
    }
}
