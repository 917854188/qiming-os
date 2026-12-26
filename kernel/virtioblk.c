/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Legacy virtio-blk driver (M5 slice 6.4).
 *
 * Drives a legacy virtio-pci block device (PCI 1af4:1001, I/O BAR0) through
 * a single virtqueue (queue 0): one request header, a 512-byte data buffer
 * and a one-byte status field chained through three descriptors.  The device
 * is polled; no virtio feature flags are negotiated so the legacy layout and
 * the 16-byte request header suffice.  The disk is registered as a 512-byte
 * block device named "vblk0", so QFS can mount it like any other disk.
 */
#include "blk.h"
#include "io.h"
#include "layout.h"
#include "pci.h"
#include "pmm.h"
#include "printf.h"
#include "string.h"

/* Legacy virtio-pci I/O register layout. */
#define VIRTIO_IO_DEV_FEATURES   0x00
#define VIRTIO_IO_GUEST_FEATURES 0x04
#define VIRTIO_IO_QUEUE_PFN      0x08
#define VIRTIO_IO_QUEUE_NUM      0x0C
#define VIRTIO_IO_QUEUE_SEL      0x0E
#define VIRTIO_IO_QUEUE_NOTIFY   0x10
#define VIRTIO_IO_STATUS         0x12
#define VIRTIO_IO_ISR            0x13
#define VIRTIO_IO_CONFIG         0x14

#define VIRTIO_STATUS_ACK       1u
#define VIRTIO_STATUS_DRIVER    2u
#define VIRTIO_STATUS_DRIVER_OK 4u

#define VRING_DESC_F_NEXT  1u
#define VRING_DESC_F_WRITE 2u
#define VRING_ALIGN        4096u

#define VBLK_SECTOR_SIZE 512
#define VBLK_REQ_BYTES   16
#define VBLK_STATUS_OFF  528
#define VBLK_IO_PAGES    1

/* Request types from the virtio block specification. */
#define VBLK_T_IN   0u
#define VBLK_T_OUT  1u
#define VBLK_T_FLUSH 4u

struct vring_desc {
    u64 addr;
    u32 len;
    u16 flags;
    u16 next;
} __attribute__((packed));

struct vring_used_elem {
    u32 id;
    u32 len;
} __attribute__((packed));

struct virtio_blk_req {
    u32 type;
    u32 reserved;
    u64 sector;
} __attribute__((packed));

struct virtio_blk_state {
    int online;
    u16 io;
    u16 qnum;
    u8 *ring;
    u64 ring_phys;
    u8 *req;
    u64 req_phys;
    u16 seen;
    struct vring_desc *desc;
    volatile u16 *avail_idx;
    volatile u16 *avail_ring;
    volatile u16 *used_idx;
    struct blockdev dev;
};

static struct virtio_blk_state g_vblk;

static void vblk_barrier(void)
{
    __asm__ volatile("mfence" ::: "memory");
}

static u32 vblk_used_offset(u16 num)
{
    u64 off = 16ull * num + 4ull + 2ull * num;
    off = (off + VRING_ALIGN - 1ull) & ~(u64)(VRING_ALIGN - 1u);
    return (u32)off;
}

static u32 vblk_ring_bytes(u16 num)
{
    u64 total = (u64)vblk_used_offset(num) + 4ull + 8ull * num;
    return (u32)((total + PAGE_SIZE - 1u) & ~(u64)(PAGE_SIZE - 1u));
}

/* Submit one request (with an optional 512-byte data stage) and poll for its
 * completion.  Returns 0 on success, -1 on timeout or device error. */
static int vblk_request(u32 type, u64 sector, int write, const u8 *out,
                        u8 *in)
{
    struct virtio_blk_state *v = &g_vblk;
    if (!v->online)
        return -1;
    struct virtio_blk_req *req = (struct virtio_blk_req *)v->req;
    req->type = type;
    req->reserved = 0;
    req->sector = sector;
    if (type == VBLK_T_OUT && out)
        memcpy(v->req + VBLK_REQ_BYTES, out, VBLK_SECTOR_SIZE);
    v->req[VBLK_STATUS_OFF] = 0xFF;

    u16 flags = irq_save();
    v->desc[0].addr = v->req_phys;
    v->desc[0].len = VBLK_REQ_BYTES;
    v->desc[0].flags = VRING_DESC_F_NEXT;
    v->desc[0].next = 1;

    u16 status_desc;
    if (type == VBLK_T_FLUSH) {
        v->desc[1].addr = v->req_phys + VBLK_STATUS_OFF;
        v->desc[1].len = 1;
        v->desc[1].flags = VRING_DESC_F_WRITE;
        v->desc[1].next = 0;
        status_desc = 1;
    } else {
        v->desc[1].addr = v->req_phys + VBLK_REQ_BYTES;
        v->desc[1].len = VBLK_SECTOR_SIZE;
        v->desc[1].flags = VRING_DESC_F_NEXT |
                           (write ? 0u : VRING_DESC_F_WRITE);
        v->desc[1].next = 2;
        v->desc[2].addr = v->req_phys + VBLK_STATUS_OFF;
        v->desc[2].len = 1;
        v->desc[2].flags = VRING_DESC_F_WRITE;
        v->desc[2].next = 0;
        status_desc = 2;
    }
    (void)status_desc;

    u16 aidx = *v->avail_idx;
    v->avail_ring[aidx % v->qnum] = 0;
    vblk_barrier();
    *v->avail_idx = (u16)(aidx + 1);
    vblk_barrier();
    outw((u16)(v->io + VIRTIO_IO_QUEUE_NOTIFY), 0);

    int done = 0;
    for (u32 i = 0; i < 4000000u; i++) {
        if (*v->used_idx != v->seen) {
            done = 1;
            break;
        }
        __asm__ volatile("pause");
    }
    if (!done) {
        irq_restore(flags);
        kprintf("[warn] virtio-blk: request timed out (type %u)\n", type);
        return -1;
    }
    vblk_barrier();
    v->seen++;
    int ok = (v->req[VBLK_STATUS_OFF] == 0);
    if (ok && type == VBLK_T_IN && in)
        memcpy(in, v->req + VBLK_REQ_BYTES, VBLK_SECTOR_SIZE);
    irq_restore(flags);
    if (!ok)
        kprintf("[warn] virtio-blk: request failed (type %u, status %u)\n",
                type, v->req[VBLK_STATUS_OFF]);
    return ok ? 0 : -1;
}

static int vblk_bounds(struct blockdev *dev, u64 lba, u32 count)
{
    if (!dev || dev->sector_size != BLK_SECTOR_SIZE)
        return -1;
    if (lba > dev->sector_count || count > dev->sector_count - lba)
        return -1;
    return 0;
}

static int vblk_read(struct blockdev *dev, u64 lba, u32 count, void *buf)
{
    if (vblk_bounds(dev, lba, count) != 0 || !buf)
        return -1;
    u8 *dst = (u8 *)buf;
    for (u32 i = 0; i < count; i++) {
        if (vblk_request(VBLK_T_IN, lba + i, 0, 0,
                         dst + (u64)i * VBLK_SECTOR_SIZE) != 0)
            return -1;
    }
    return 0;
}

static int vblk_write(struct blockdev *dev, u64 lba, u32 count, const void *buf)
{
    if (vblk_bounds(dev, lba, count) != 0 || !buf)
        return -1;
    const u8 *src = (const u8 *)buf;
    for (u32 i = 0; i < count; i++) {
        if (vblk_request(VBLK_T_OUT, lba + i, 1,
                         src + (u64)i * VBLK_SECTOR_SIZE, 0) != 0)
            return -1;
    }
    (void)vblk_request(VBLK_T_FLUSH, 0, 1, 0, 0);
    return 0;
}

void virtio_blk_probe(void)
{
    u8 bus = 0, dev = 0, fn = 0;
    if (pci_find(0x1AF4, 0x1001, &bus, &dev, &fn) != 0)
        return;
    u16 cmd = pci_read16(bus, dev, fn, 0x04);
    cmd |= (1u << 0) | (1u << 2); /* I/O space + bus master */
    pci_write16(bus, dev, fn, 0x04, cmd);
    u32 bar0 = pci_read32(bus, dev, fn, 0x10);
    if (!(bar0 & 1u)) {
        kprintf("[warn] virtio-blk: BAR0 is not an I/O BAR (0x%08x)\n", bar0);
        return;
    }
    u16 io = (u16)(bar0 & ~0x3u);

    memset(&g_vblk, 0, sizeof(g_vblk));
    g_vblk.io = io;

    outb((u16)(io + VIRTIO_IO_STATUS), 0); /* reset */
    for (int i = 0; i < 1000; i++)
        __asm__ volatile("pause");
    outb((u16)(io + VIRTIO_IO_STATUS), VIRTIO_STATUS_ACK);
    outb((u16)(io + VIRTIO_IO_STATUS),
         VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER);

    (void)inl((u16)(io + VIRTIO_IO_DEV_FEATURES));
    outl((u16)(io + VIRTIO_IO_GUEST_FEATURES), 0);

    outw((u16)(io + VIRTIO_IO_QUEUE_SEL), 0);
    u16 qnum = inw((u16)(io + VIRTIO_IO_QUEUE_NUM));
    if (qnum < 3 || qnum > 256) {
        kprintf("[warn] virtio-blk: invalid queue size %u\n", qnum);
        return;
    }
    u32 bytes = vblk_ring_bytes(qnum);
    u32 pages = (bytes + PAGE_SIZE - 1u) / PAGE_SIZE;
    u64 ring_phys = pmm_alloc_frames(pages);
    if (!ring_phys) {
        kprintf("[warn] virtio-blk: out of frames for the virtqueue\n");
        return;
    }
    u8 *ring = (u8 *)phys_to_virt(ring_phys);
    memset(ring, 0, pages * PAGE_SIZE);
    outl((u16)(io + VIRTIO_IO_QUEUE_PFN), (u32)(ring_phys >> 12));

    u64 req_phys = pmm_alloc_frames(VBLK_IO_PAGES);
    if (!req_phys) {
        kprintf("[warn] virtio-blk: out of frames for the request buffer\n");
        return;
    }
    u8 *req = (u8 *)phys_to_virt(req_phys);
    memset(req, 0, VBLK_IO_PAGES * PAGE_SIZE);

    u64 capacity = (u64)inl((u16)(io + VIRTIO_IO_CONFIG)) |
                   ((u64)inl((u16)(io + VIRTIO_IO_CONFIG + 4)) << 32);
    if (capacity == 0) {
        kprintf("[warn] virtio-blk: device reports zero capacity\n");
        return;
    }

    outb((u16)(io + VIRTIO_IO_STATUS),
         VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER | VIRTIO_STATUS_DRIVER_OK);

    g_vblk.qnum = qnum;
    g_vblk.ring = ring;
    g_vblk.ring_phys = ring_phys;
    g_vblk.req = req;
    g_vblk.req_phys = req_phys;
    g_vblk.seen = 0;
    g_vblk.desc = (struct vring_desc *)ring;
    g_vblk.avail_idx = (volatile u16 *)(ring + 16u * qnum + 2);
    g_vblk.avail_ring = (volatile u16 *)(ring + 16u * qnum + 4);
    u8 *used = ring + vblk_used_offset(qnum);
    g_vblk.used_idx = (volatile u16 *)(used + 2);

    memset(&g_vblk.dev, 0, sizeof(g_vblk.dev));
    strcpy(g_vblk.dev.name, "vblk0");
    g_vblk.dev.sector_size = BLK_SECTOR_SIZE;
    g_vblk.dev.sector_count = capacity;
    g_vblk.dev.read = vblk_read;
    g_vblk.dev.write = vblk_write;
    g_vblk.dev.priv = &g_vblk;
    g_vblk.online = 1;
    blk_register(&g_vblk.dev);

    kprintf("[ ok ] virtio-blk: controller 1af4:1001 at %02x:%02x.%u, capacity %llu sectors\n",
            bus, dev, fn, capacity);
    kprintf("[ ok ] virtio-blk: vblk0 (%llu sectors)\n", capacity);
}
