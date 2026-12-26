/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * USB mass-storage driver (M5 slice 5.9).
 *
 * Implements the Bulk-Only Transport (BOT) with the SCSI transparent
 * command set over the UHCI bulk endpoints: TEST UNIT READY, INQUIRY,
 * READ CAPACITY (10), READ (10), WRITE (10) and SYNCHRONIZE CACHE (10).
 * One 512-byte sector is moved per command and the disk is registered as
 * block device "usb0".  Transfers are polled and do not depend on timer
 * interrupts, so the block callbacks also work while interrupts are masked
 * around a QFS table update.
 */
#include "usb.h"
#include "blk.h"
#include "io.h"
#include "layout.h"
#include "pmm.h"
#include "printf.h"
#include "qfs.h"
#include "string.h"

#define MSD_SECTOR_SIZE 512
#define MSD_IO_DATA 0
#define MSD_IO_CBW  512
#define MSD_IO_CSW  (MSD_IO_CBW + 32)
#define MSD_CBW_BYTES 31
#define MSD_CSW_BYTES 13

struct usb_msd {
    int online;
    struct usb_bulk_endpoint ep;
    struct blockdev dev;
    u32 tag;
    int in_toggle;
    int out_toggle;
    u8 *io;
};

static struct usb_msd g_msd;

static u32 rd_le32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) |
           ((u32)p[3] << 24);
}

static u32 rd_be32(const u8 *p)
{
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) |
           (u32)p[3];
}

static void wr_le32(u8 *p, u32 v)
{
    p[0] = (u8)(v & 0xFF);
    p[1] = (u8)((v >> 8) & 0xFF);
    p[2] = (u8)((v >> 16) & 0xFF);
    p[3] = (u8)((v >> 24) & 0xFF);
}

/* One BOT transaction: CBW (OUT) -> optional data stage -> CSW (IN). */
static int msd_bot(const u8 *cdb, u8 cdb_len, u32 data_len, int dir_in)
{
    struct usb_msd *m = &g_msd;
    u8 *cbw = m->io + MSD_IO_CBW;
    u8 *csw = m->io + MSD_IO_CSW;
    memset(cbw, 0, MSD_CBW_BYTES);
    cbw[0] = 'U';
    cbw[1] = 'S';
    cbw[2] = 'B';
    cbw[3] = 'C';
    u32 tag = ++m->tag;
    wr_le32(cbw + 4, tag);
    wr_le32(cbw + 8, data_len);
    cbw[12] = (u8)(dir_in ? 0x80 : 0x00);
    cbw[13] = 0;
    cbw[14] = cdb_len;
    memcpy(cbw + 15, cdb, cdb_len);
    if (usb_bulk_transfer(&m->ep, 0, cbw, MSD_CBW_BYTES, &m->out_toggle) < 0)
        return -1;
    if (data_len > 0) {
        int r = usb_bulk_transfer(&m->ep, dir_in, m->io + MSD_IO_DATA,
                                  (u16)data_len,
                                  dir_in ? &m->in_toggle : &m->out_toggle);
        if (r < 0 || (u32)r != data_len)
            return -1;
    }
    memset(csw, 0, MSD_CSW_BYTES);
    int n = usb_bulk_transfer(&m->ep, 1, csw, MSD_CSW_BYTES, &m->in_toggle);
    if (n != MSD_CSW_BYTES)
        return -1;
    if (rd_le32(csw) != 0x53425355u || rd_le32(csw + 4) != tag ||
        csw[12] != 0)
        return -1;
    return 0;
}

static int msd_inquiry(char *product, size_t cap)
{
    struct usb_msd *m = &g_msd;
    u8 cdb[16];
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x12; /* INQUIRY */
    cdb[4] = 36;
    if (msd_bot(cdb, 6, 36, 1) != 0)
        return -1;
    const u8 *in = m->io + MSD_IO_DATA;
    if ((in[0] & 0x1Fu) != 0)
        return -1; /* not a direct-access block device */
    int n = 0;
    for (int i = 0; i < 16 && n + 1 < (int)cap; i++) {
        u8 c = in[16 + i];
        if (c == 0)
            break;
        product[n++] = (char)c;
    }
    while (n > 0 && product[n - 1] == ' ')
        n--;
    product[n] = '\0';
    return 0;
}

static int msd_capacity(u64 *sectors)
{
    struct usb_msd *m = &g_msd;
    u8 cdb[16];
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x25; /* READ CAPACITY (10) */
    if (msd_bot(cdb, 10, 8, 1) != 0)
        return -1;
    const u8 *in = m->io + MSD_IO_DATA;
    u32 last = rd_be32(in);
    u32 block_len = rd_be32(in + 4);
    if (block_len != MSD_SECTOR_SIZE)
        return -1;
    *sectors = (u64)last + 1;
    return 0;
}

static int msd_sync(void)
{
    u8 cdb[16];
    memset(cdb, 0, sizeof(cdb));
    cdb[0] = 0x35; /* SYNCHRONIZE CACHE (10) */
    return msd_bot(cdb, 10, 0, 0);
}

/* Move one or more 512-byte sectors with READ (10) / WRITE (10). */
static int msd_xfer10(int write, u64 lba, u32 count, void *buf)
{
    struct usb_msd *m = &g_msd;
    if (!m->online || !buf || count == 0)
        return -1;
    if (lba > m->dev.sector_count ||
        count > m->dev.sector_count - lba)
        return -1;
    for (u32 i = 0; i < count; i++) {
        u8 cdb[16];
        memset(cdb, 0, sizeof(cdb));
        cdb[0] = (u8)(write ? 0x2A : 0x28);
        u32 l = (u32)(lba + i);
        cdb[2] = (u8)((l >> 24) & 0xFF);
        cdb[3] = (u8)((l >> 16) & 0xFF);
        cdb[4] = (u8)((l >> 8) & 0xFF);
        cdb[5] = (u8)(l & 0xFF);
        cdb[8] = 1; /* one block */
        if (!write) {
            if (msd_bot(cdb, 10, MSD_SECTOR_SIZE, 1) != 0)
                return -1;
            memcpy((u8 *)buf + (size_t)i * MSD_SECTOR_SIZE,
                   m->io + MSD_IO_DATA, MSD_SECTOR_SIZE);
        } else {
            memcpy(m->io + MSD_IO_DATA,
                   (const u8 *)buf + (size_t)i * MSD_SECTOR_SIZE,
                   MSD_SECTOR_SIZE);
            if (msd_bot(cdb, 10, MSD_SECTOR_SIZE, 0) != 0)
                return -1;
        }
    }
    if (write)
        (void)msd_sync();
    return 0;
}

static int usbmsd_read(struct blockdev *dev, u64 lba, u32 count, void *buf)
{
    (void)dev;
    return msd_xfer10(0, lba, count, buf);
}

static int usbmsd_write(struct blockdev *dev, u64 lba, u32 count,
                        const void *buf)
{
    (void)dev;
    return msd_xfer10(1, lba, count, (void *)buf);
}

void usb_msd_attach(const struct usb_bulk_endpoint *ep, const char *product)
{
    struct usb_msd *m = &g_msd;
    if (m->online || !ep)
        return;
    if (!ep->ep_in || !ep->ep_out || !ep->ep_in_max || !ep->ep_out_max) {
        kprintf("[warn] usb-msd: bulk endpoints missing\n");
        return;
    }
    memset(m, 0, sizeof(*m));
    m->ep = *ep;
    u64 io_pa = pmm_alloc_frames(1);
    if (!io_pa) {
        kprintf("[warn] usb-msd: no DMA buffer available\n");
        return;
    }
    m->io = (u8 *)phys_to_virt(io_pa);
    memset(m->io, 0, PAGE_SIZE);

    u8 tur[16];
    memset(tur, 0, sizeof(tur));
    int ok = -1;
    u64 flags = irq_save();
    for (int i = 0; i < 5; i++) {
        if (msd_bot(tur, 6, 0, 0) == 0) {
            ok = 0;
            break;
        }
    }
    char model[24];
    model[0] = '\0';
    if (ok == 0)
        ok = msd_inquiry(model, sizeof(model));
    u64 sectors = 0;
    if (ok == 0)
        ok = msd_capacity(&sectors);
    irq_restore(flags);
    if (ok != 0) {
        kprintf("[warn] usb-msd: drive not ready\n");
        return;
    }
    if (model[0] == '\0') {
        if (product && product[0]) {
            strncpy(model, product, sizeof(model) - 1);
            model[sizeof(model) - 1] = '\0';
        } else {
            strcpy(model, "USB disk");
        }
    }

    m->online = 1;
    memset(&m->dev, 0, sizeof(m->dev));
    strncpy(m->dev.name, "usb0", sizeof(m->dev.name) - 1);
    m->dev.sector_size = MSD_SECTOR_SIZE;
    m->dev.sector_count = sectors;
    m->dev.read = usbmsd_read;
    m->dev.write = usbmsd_write;
    m->dev.priv = m;
    blk_register(&m->dev);
    kprintf("[ ok ] usb-msd: usb0: %s (%llu sectors)\n", model, sectors);
#ifdef CONFIG_QFS
    /* USB devices are enumerated after the block layer scanned for a QFS1
     * filesystem, so give the new disk a chance to become /disk. */
    if (!qfs_mounted() && qfs_mount_dev(&m->dev))
        ;
#endif
}
