/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * NVMe (NVM Express) host controller driver (M5 slice 6.0).
 *
 * Polled, single-command-at-a-time driver: finds the first NVMe controller
 * (PCI class 01/08/02), maps BAR0 into the shared kernel MMIO window, brings
 * the controller up through the admin queue (Identify controller/namespace,
 * Create I/O CQ and SQ) and registers namespace 1 as a 512-byte block device
 * ("nvme0").  Every transfer moves one 512-byte sector through a page-aligned
 * DMA buffer (PRP1) and waits for the completion entry's phase tag; writes
 * are followed by an NVM Flush.
 */
#include "nvme.h"
#include "blk.h"
#include "io.h"
#include "layout.h"
#include "paging.h"
#include "pci.h"
#include "pmm.h"
#include "printf.h"
#include "string.h"

/* Controller registers */
#define NVME_CAP      0x00
#define NVME_INTMS    0x0C
#define NVME_INTMC    0x10
#define NVME_CC       0x14
#define NVME_CSTS     0x1C
#define NVME_AQA      0x24
#define NVME_ASQ      0x28
#define NVME_ACQ      0x30
#define NVME_DOORBELL 0x1000

#define NVME_CC_EN      (1u << 0)
#define NVME_CC_IOSQES  (6u << 16)  /* 64-byte submission entries */
#define NVME_CC_IOCQES  (4u << 20)  /* 16-byte completion entries */
#define NVME_CSTS_RDY   (1u << 0)

/* Admin command opcodes */
#define NVME_ADM_CREATE_SQ 0x01
#define NVME_ADM_CREATE_CQ 0x05
#define NVME_ADM_IDENTIFY  0x06

/* NVM I/O command opcodes */
#define NVME_NVM_FLUSH 0x00
#define NVME_NVM_WRITE 0x01
#define NVME_NVM_READ  0x02

#define NVME_QUEUE_SIZE  8
#define NVME_CMD_TIMEOUT 4000000
#define NVME_REG_TIMEOUT 4000000

struct nvme_ctrl {
    int ready;
    u32 nsid;
    u64 sectors;
    u32 dstrd;
    char model[41];
    char serial[21];
    u8 *asq;
    u8 *acq;
    u8 *iosq;
    u8 *iocq;
    u8 *data;
    u64 data_phys;
    u16 asq_tail;
    u16 acq_head;
    u32 acq_phase;
    u16 iosq_tail;
    u16 iocq_head;
    u32 iocq_phase;
    u16 next_cid;
};

static volatile u32 *g_mmio;
static struct nvme_ctrl g_ctrl;
static struct blockdev g_dev;

static u32 nvme_read(u32 off)
{
    return g_mmio[off >> 2];
}

static void nvme_write(u32 off, u32 val)
{
    g_mmio[off >> 2] = val;
}

static void nvme_barrier(void)
{
    __asm__ volatile("mfence" ::: "memory");
}

static void put16(u8 *p, u16 v)
{
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
}

static void put32(u8 *p, u32 v)
{
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
    p[2] = (u8)(v >> 16);
    p[3] = (u8)(v >> 24);
}

static void put64(u8 *p, u64 v)
{
    put32(p, (u32)v);
    put32(p + 4, (u32)(v >> 32));
}

static u32 get32(const u8 *p)
{
    return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) |
           ((u32)p[3] << 24);
}

static u64 get64(const u8 *p)
{
    return (u64)get32(p) | ((u64)get32(p + 4) << 32);
}

static u32 nvme_stride(const struct nvme_ctrl *c)
{
    return 4u << c->dstrd;
}

static void nvme_cmd_setup(u8 *slot, u8 opcode, u32 nsid, u16 cid,
                           u64 prp1, u64 prp2, u32 cdw10, u32 cdw11, u32 cdw12)
{
    memset(slot, 0, 64);
    slot[0] = opcode;
    put16(slot + 2, cid);
    put32(slot + 4, nsid);
    put64(slot + 24, prp1);
    put64(slot + 32, prp2);
    put32(slot + 40, cdw10);
    put32(slot + 44, cdw11);
    put32(slot + 48, cdw12);
}

static int nvme_admin_submit(struct nvme_ctrl *c, u8 opcode, u32 nsid,
                             u64 prp1, u64 prp2, u32 cdw10, u32 cdw11)
{
    u16 cid = ++c->next_cid;
    if (cid == 0)
        cid = ++c->next_cid;
    u8 *slot = c->asq + (u32)c->asq_tail * 64;
    nvme_cmd_setup(slot, opcode, nsid, cid, prp1, prp2, cdw10, cdw11, 0);
    nvme_barrier();
    c->asq_tail = (u16)((c->asq_tail + 1) % NVME_QUEUE_SIZE);
    nvme_write(NVME_DOORBELL, c->asq_tail);
    for (u32 i = 0; i < NVME_CMD_TIMEOUT; i++) {
        u8 *cp = c->acq + (u32)c->acq_head * 16;
        u32 dw3 = get32(cp + 12);
        u32 status = dw3 >> 16;
        if ((status & 1u) == c->acq_phase) {
            u32 code = (status >> 1) & 0xFFu;
            u32 type = (status >> 9) & 7u;
            u16 got = (u16)(dw3 & 0xFFFFu);
            c->acq_head = (u16)((c->acq_head + 1) % NVME_QUEUE_SIZE);
            if (c->acq_head == 0)
                c->acq_phase ^= 1u;
            nvme_barrier();
            nvme_write(NVME_DOORBELL + nvme_stride(c), c->acq_head);
            if (got != cid)
                return -1;
            return (code == 0 && type == 0) ? 0 : -1;
        }
        __asm__ volatile("pause");
    }
    return -1;
}

static int nvme_io_submit(struct nvme_ctrl *c, u8 opcode, u64 prp1, u64 slba)
{
    u16 cid = ++c->next_cid;
    if (cid == 0)
        cid = ++c->next_cid;
    u8 *slot = c->iosq + (u32)c->iosq_tail * 64;
    nvme_cmd_setup(slot, opcode, c->nsid, cid, prp1, 0, (u32)slba,
                   (u32)(slba >> 32), 0);
    nvme_barrier();
    c->iosq_tail = (u16)((c->iosq_tail + 1) % NVME_QUEUE_SIZE);
    nvme_write(NVME_DOORBELL + 2 * nvme_stride(c), c->iosq_tail);
    for (u32 i = 0; i < NVME_CMD_TIMEOUT; i++) {
        u8 *cp = c->iocq + (u32)c->iocq_head * 16;
        u32 dw3 = get32(cp + 12);
        u32 status = dw3 >> 16;
        if ((status & 1u) == c->iocq_phase) {
            u32 code = (status >> 1) & 0xFFu;
            u32 type = (status >> 9) & 7u;
            u16 got = (u16)(dw3 & 0xFFFFu);
            c->iocq_head = (u16)((c->iocq_head + 1) % NVME_QUEUE_SIZE);
            if (c->iocq_head == 0)
                c->iocq_phase ^= 1u;
            nvme_barrier();
            nvme_write(NVME_DOORBELL + 3 * nvme_stride(c), c->iocq_head);
            if (got != cid)
                return -1;
            return (code == 0 && type == 0) ? 0 : -1;
        }
        __asm__ volatile("pause");
    }
    return -1;
}

static int nvme_identify(struct nvme_ctrl *c, u32 cns, u32 nsid)
{
    memset(c->data, 0, PAGE_SIZE);
    nvme_barrier();
    return nvme_admin_submit(c, NVME_ADM_IDENTIFY, nsid, c->data_phys, 0,
                             cns, 0);
}

static void trim_right(char *s, int len)
{
    for (int i = len - 1; i >= 0; i--) {
        if (s[i] == ' ' || s[i] == '\0')
            s[i] = '\0';
        else
            break;
    }
}

static int nvme_read_sector(struct blockdev *dev, u64 lba, u32 count, void *buf)
{
    struct nvme_ctrl *c = dev->priv;
    if (!c || !c->ready || !buf || count == 0)
        return -1;
    if (lba > c->sectors || count > c->sectors - lba)
        return -1;
    u8 *out = (u8 *)buf;
    for (u32 i = 0; i < count; i++) {
        u64 flags = irq_save();
        int r = nvme_io_submit(c, NVME_NVM_READ, c->data_phys, lba + i);
        if (r == 0)
            memcpy(out + (u32)i * BLK_SECTOR_SIZE, c->data, BLK_SECTOR_SIZE);
        irq_restore(flags);
        if (r != 0)
            return -1;
    }
    return 0;
}

static int nvme_write_sector(struct blockdev *dev, u64 lba, u32 count,
                             const void *buf)
{
    struct nvme_ctrl *c = dev->priv;
    if (!c || !c->ready || !buf || count == 0)
        return -1;
    if (lba > c->sectors || count > c->sectors - lba)
        return -1;
    const u8 *in = (const u8 *)buf;
    for (u32 i = 0; i < count; i++) {
        memcpy(c->data, in + (u32)i * BLK_SECTOR_SIZE, BLK_SECTOR_SIZE);
        nvme_barrier();
        u64 flags = irq_save();
        int r = nvme_io_submit(c, NVME_NVM_WRITE, c->data_phys, lba + i);
        irq_restore(flags);
        if (r != 0)
            return -1;
    }
    u64 flags = irq_save();
    int fr = nvme_io_submit(c, NVME_NVM_FLUSH, 0, 0);
    irq_restore(flags);
    return fr == 0 ? 0 : -1;
}

static int nvme_map_bar(u8 bus, u8 dev, u8 fn, u64 *bar_out)
{
    u32 bar0 = pci_read32(bus, dev, fn, 0x10);
    u64 bar = (u64)(bar0 & ~0xFu);
    if ((bar0 & 0x6u) == 0x4u) {
        /* 64-bit memory BAR: the upper half lives in the next BAR. */
        u32 hi = pci_read32(bus, dev, fn, 0x14);
        bar |= (u64)hi << 32;
    }
    if (!bar) {
        kprintf("[warn] nvme: controller has no BAR0\n");
        return -1;
    }
    for (u64 i = 0; i < NVME_MMIO_SIZE / PAGE_SIZE; i++) {
        if (!paging_map(paging_kernel_pml4(), NVME_MMIO_BASE + i * PAGE_SIZE,
                        bar + i * PAGE_SIZE, PTE_RW | PTE_PCD | PTE_PWT)) {
            kprintf("[warn] nvme: cannot map BAR0 0x%08x\n", (u32)bar);
            return -1;
        }
    }
    *bar_out = bar;
    return 0;
}

void nvme_probe(void)
{
    u8 bus, dev, fn;
    if (pci_find_class(0x01, 0x08, 0x02, &bus, &dev, &fn) != 0)
        return;

    u16 cmd = pci_read16(bus, dev, fn, 0x04);
    cmd |= (1u << 1) | (1u << 2); /* memory space + bus master */
    pci_write16(bus, dev, fn, 0x04, cmd);

    u64 bar = 0;
    if (nvme_map_bar(bus, dev, fn, &bar) != 0)
        return;
    g_mmio = (volatile u32 *)NVME_MMIO_BASE;

    /* Disable the controller before programming the admin queue. */
    nvme_write(NVME_CC, 0);
    for (u32 i = 0; i < NVME_REG_TIMEOUT; i++) {
        if (!(nvme_read(NVME_CSTS) & NVME_CSTS_RDY))
            break;
        __asm__ volatile("pause");
    }

    u64 cap = (u64)nvme_read(NVME_CAP) | ((u64)nvme_read(NVME_CAP + 4) << 32);
    u32 mqes = (u32)(cap & 0xFFFFu);
    u32 dstrd = (u32)((cap >> 32) & 0xFu);
    u32 mpsmin = (u32)((cap >> 48) & 0xFu);
    if (mqes + 1 < NVME_QUEUE_SIZE || mpsmin > 0) {
        kprintf("[warn] nvme: unsupported controller (MQES %u, MPSMIN %u)\n",
                mqes, mpsmin);
        return;
    }
    nvme_write(NVME_INTMS, 0xFFFFFFFFu);
    nvme_write(NVME_INTMC, 0xFFFFFFFFu);

    memset(&g_ctrl, 0, sizeof(g_ctrl));
    struct nvme_ctrl *c = &g_ctrl;
    c->dstrd = dstrd;
    c->acq_phase = 1;
    c->iocq_phase = 1;

    u64 p_asq = pmm_alloc_frames(1);
    u64 p_acq = pmm_alloc_frames(1);
    u64 p_iosq = pmm_alloc_frames(1);
    u64 p_iocq = pmm_alloc_frames(1);
    u64 p_data = pmm_alloc_frames(1);
    if (!p_asq || !p_acq || !p_iosq || !p_iocq || !p_data) {
        kprintf("[warn] nvme: out of DMA memory\n");
        return;
    }
    c->asq = (u8 *)phys_to_virt(p_asq);
    c->acq = (u8 *)phys_to_virt(p_acq);
    c->iosq = (u8 *)phys_to_virt(p_iosq);
    c->iocq = (u8 *)phys_to_virt(p_iocq);
    c->data = (u8 *)phys_to_virt(p_data);
    c->data_phys = p_data;
    memset(c->asq, 0, PAGE_SIZE);
    memset(c->acq, 0, PAGE_SIZE);
    memset(c->iosq, 0, PAGE_SIZE);
    memset(c->iocq, 0, PAGE_SIZE);
    memset(c->data, 0, PAGE_SIZE);

    nvme_write(NVME_AQA, ((NVME_QUEUE_SIZE - 1) << 16) |
                          (NVME_QUEUE_SIZE - 1));
    nvme_write(NVME_ASQ, (u32)p_asq);
    nvme_write(NVME_ASQ + 4, (u32)(p_asq >> 32));
    nvme_write(NVME_ACQ, (u32)p_acq);
    nvme_write(NVME_ACQ + 4, (u32)(p_acq >> 32));
    nvme_barrier();
    nvme_write(NVME_CC, NVME_CC_EN | NVME_CC_IOSQES | NVME_CC_IOCQES);
    int ready = 0;
    for (u32 i = 0; i < NVME_REG_TIMEOUT; i++) {
        if (nvme_read(NVME_CSTS) & NVME_CSTS_RDY) {
            ready = 1;
            break;
        }
        __asm__ volatile("pause");
    }
    if (!ready) {
        kprintf("[warn] nvme: controller did not become ready\n");
        return;
    }

    if (nvme_identify(c, 1, 0) != 0) {
        kprintf("[warn] nvme: identify controller failed\n");
        return;
    }
    memcpy(c->serial, c->data + 4, 20);
    c->serial[20] = '\0';
    trim_right(c->serial, 20);
    memcpy(c->model, c->data + 24, 40);
    c->model[40] = '\0';
    trim_right(c->model, 40);

    if (nvme_identify(c, 0, 1) != 0) {
        kprintf("[warn] nvme: identify namespace 1 failed\n");
        return;
    }
    u64 nsze = get64(c->data);
    u32 flbas = c->data[26];
    u32 lbaf = flbas & 0x0Fu;
    if (lbaf >= 16 || nsze == 0) {
        kprintf("[warn] nvme: namespace 1 has no valid LBA format\n");
        return;
    }
    const u8 *fmt = c->data + 128 + lbaf * 4;
    u32 lbads = fmt[2];
    u32 ms = fmt[3];
    if (lbads != 9 || ms != 0) {
        kprintf("[warn] nvme: namespace 1 is not 512-byte sectors (LBADS %u, MS %u)\n",
                lbads, ms);
        return;
    }

    if (nvme_admin_submit(c, NVME_ADM_CREATE_CQ, 0, p_iocq, 0,
                          ((NVME_QUEUE_SIZE - 1) << 16) | 1u, 1u) != 0) {
        kprintf("[warn] nvme: create I/O completion queue failed\n");
        return;
    }
    if (nvme_admin_submit(c, NVME_ADM_CREATE_SQ, 0, p_iosq, 0,
                          ((NVME_QUEUE_SIZE - 1) << 16) | 1u,
                          (1u << 16) | 1u) != 0) {
        kprintf("[warn] nvme: create I/O submission queue failed\n");
        return;
    }

    c->nsid = 1;
    c->sectors = nsze;
    c->ready = 1;

    memset(&g_dev, 0, sizeof(g_dev));
    strcpy(g_dev.name, "nvme0");
    g_dev.sector_size = BLK_SECTOR_SIZE;
    g_dev.sector_count = nsze;
    g_dev.read = nvme_read_sector;
    g_dev.write = nvme_write_sector;
    g_dev.priv = c;
    blk_register(&g_dev);

    kprintf("[ ok ] nvme: controller at %02x:%02x.%u, BAR0 0x%08x, serial %s\n",
            bus, dev, fn, (u32)bar, c->serial);
    kprintf("[ ok ] nvme: nvme0: %s (%llu sectors)\n", c->model, nsze);
}
