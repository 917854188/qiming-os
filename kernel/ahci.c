/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * AHCI (SATA) host controller driver (M5 slice 5.8).
 *
 * Polled, single-command-at-a-time driver: finds the first AHCI controller
 * (PCI class 01/06/01), maps its ABAR into the shared kernel MMIO window and
 * registers every attached disk as a 512-byte block device ("ahci0", ...).
 * Each port has one command header in the command list, one 256-byte command
 * table (H2D register FIS + one PRDT entry) and a shared 4 KiB DMA buffer, so
 * at most 8 sectors are moved per command.  Interrupts stay masked around a
 * command; QEMU completes it within a few polls.
 */
#include "ahci.h"
#include "blk.h"
#include "io.h"
#include "layout.h"
#include "paging.h"
#include "pci.h"
#include "pmm.h"
#include "printf.h"
#include "string.h"

/* HBA global registers */
#define HBA_CAP 0x00
#define HBA_GHC 0x04
#define HBA_PI 0x0C
#define HBA_PORT_BASE 0x100
#define HBA_PORT_STRIDE 0x80

/* Port registers */
#define PX_CLB 0x00
#define PX_CLBU 0x04
#define PX_FB 0x08
#define PX_FBU 0x0C
#define PX_IS 0x10
#define PX_IE 0x14
#define PX_CMD 0x18
#define PX_TFD 0x20
#define PX_SSTS 0x28
#define PX_SERR 0x30
#define PX_CI 0x38

#define GHC_AE (1u << 31)
#define PXCMD_ST 1u
#define PXCMD_SUD (1u << 1)
#define PXCMD_POD (1u << 2)
#define PXCMD_FRE (1u << 4)
#define PXCMD_CR (1u << 15)
#define PXIS_TFES (1u << 30)
#define TFD_ERR 1u

#define ATA_CMD_READ_DMA_EXT 0x25
#define ATA_CMD_WRITE_DMA_EXT 0x35
#define ATA_CMD_FLUSH_EXT 0xEA
#define ATA_CMD_IDENTIFY 0xEC

#define AHCI_MAX_PORTS 6
#define AHCI_SECTORS_PER_CMD 8
#define AHCI_CMD_TIMEOUT 2000000

struct ahci_cmd_hdr {
    u32 dw0;
    u32 dw1;
    u32 ctba;
    u32 ctbau;
    u32 rsv[4];
};

struct ahci_prdt {
    u32 dba;
    u32 dbau;
    u32 rsv;
    u32 dbc;
};

struct ahci_port {
    struct blockdev *dev;
    u8 port;
    u32 clb_phys;
    u32 ct_phys;
};

static volatile u32 *g_mmio;
static u64 g_dma_phys;
static u8 *g_dma;
static struct blockdev g_devs[AHCI_MAX_PORTS];
static struct ahci_port g_ports[AHCI_MAX_PORTS];

static u32 hba_read(u32 off)
{
    return g_mmio[off >> 2];
}

static void hba_write(u32 off, u32 val)
{
    g_mmio[off >> 2] = val;
}

static void dma_barrier(void)
{
    __asm__ volatile("mfence" ::: "memory");
}

static int ahci_wait_ci(u32 base)
{
    for (int i = 0; i < AHCI_CMD_TIMEOUT; i++) {
        if (!(hba_read(base + PX_CI) & 1u))
            return 0;
        __asm__ volatile("pause");
    }
    return -1;
}

static int ahci_wait_ready(u32 base)
{
    for (int i = 0; i < AHCI_CMD_TIMEOUT; i++) {
        if (!(hba_read(base + PX_CMD) & PXCMD_CR))
            return 0;
        __asm__ volatile("pause");
    }
    return -1;
}

/* Issue one command through slot 0 of the port's command list. */
static int ahci_cmd(struct ahci_port *p, u8 cmd, u64 lba, u16 count,
                    int write, int has_data)
{
    u32 base = HBA_PORT_BASE + (u32)p->port * HBA_PORT_STRIDE;
    struct ahci_cmd_hdr *hdr =
        (struct ahci_cmd_hdr *)phys_to_virt((u64)p->clb_phys);
    u8 *ct = (u8 *)phys_to_virt((u64)p->ct_phys);

    memset(ct, 0, 0x100);
    hdr->dw0 = 5u | (write ? (1u << 6) : 0u) | (has_data ? (1u << 16) : 0u);
    hdr->dw1 = 0;
    hdr->ctba = p->ct_phys;
    hdr->ctbau = 0;

    /* Host-to-device register FIS. */
    ct[0] = 0x27;
    ct[1] = 0x80;
    ct[2] = cmd;
    ct[3] = 0; /* features low */
    ct[4] = (u8)(lba);
    ct[5] = (u8)(lba >> 8);
    ct[6] = (u8)(lba >> 16);
    ct[7] = (cmd == ATA_CMD_IDENTIFY) ? 0x00 : 0x40; /* LBA mode */
    ct[8] = (u8)(lba >> 24);
    ct[9] = (u8)(lba >> 32);
    ct[10] = (u8)(lba >> 40);
    ct[11] = 0; /* features high */
    ct[12] = (u8)(count);
    ct[13] = (u8)(count >> 8);

    if (has_data) {
        struct ahci_prdt *prdt = (struct ahci_prdt *)(ct + 0x80);
        u32 bytes = (cmd == ATA_CMD_IDENTIFY) ? 512u
                                              : (u32)count * BLK_SECTOR_SIZE;
        prdt->dba = (u32)g_dma_phys;
        prdt->dbau = (u32)(g_dma_phys >> 32);
        prdt->rsv = 0;
        prdt->dbc = (bytes - 1u) | (1u << 31); /* IOC */
    }
    dma_barrier();
    hba_write(base + PX_IS, 0xFFFFFFFFu);
    hba_write(base + PX_CI, 1u);
    dma_barrier();
    if (ahci_wait_ci(base) != 0) {
        kprintf("[warn] ahci: port %u: command 0x%02x timed out\n",
                p->port, cmd);
        return -1;
    }
    if ((hba_read(base + PX_IS) & PXIS_TFES) ||
        (hba_read(base + PX_TFD) & TFD_ERR)) {
        kprintf("[warn] ahci: port %u: command 0x%02x failed (is 0x%08x tfd 0x%08x)\n",
                p->port, cmd, hba_read(base + PX_IS), hba_read(base + PX_TFD));
        hba_write(base + PX_IS, 0xFFFFFFFFu);
        return -1;
    }
    hba_write(base + PX_IS, 0xFFFFFFFFu);
    return 0;
}

static int ahci_read(struct blockdev *dev, u64 lba, u32 count, void *buf)
{
    struct ahci_port *p = dev->priv;
    u8 *dst = (u8 *)buf;
    if (!p || !buf || lba > dev->sector_count ||
        count > dev->sector_count - lba)
        return -1;
    u64 flags = irq_save();
    while (count > 0) {
        u32 n = count > AHCI_SECTORS_PER_CMD ? AHCI_SECTORS_PER_CMD : count;
        if (ahci_cmd(p, ATA_CMD_READ_DMA_EXT, lba, (u16)n, 0, 1) != 0) {
            irq_restore(flags);
            return -1;
        }
        dma_barrier();
        memcpy(dst, g_dma, (size_t)n * BLK_SECTOR_SIZE);
        dst += (size_t)n * BLK_SECTOR_SIZE;
        lba += n;
        count -= n;
    }
    irq_restore(flags);
    return 0;
}

static int ahci_write(struct blockdev *dev, u64 lba, u32 count, const void *buf)
{
    struct ahci_port *p = dev->priv;
    const u8 *src = (const u8 *)buf;
    if (!p || !buf || lba > dev->sector_count ||
        count > dev->sector_count - lba)
        return -1;
    u64 flags = irq_save();
    while (count > 0) {
        u32 n = count > AHCI_SECTORS_PER_CMD ? AHCI_SECTORS_PER_CMD : count;
        memcpy(g_dma, src, (size_t)n * BLK_SECTOR_SIZE);
        dma_barrier();
        if (ahci_cmd(p, ATA_CMD_WRITE_DMA_EXT, lba, (u16)n, 1, 1) != 0) {
            irq_restore(flags);
            return -1;
        }
        src += (size_t)n * BLK_SECTOR_SIZE;
        lba += n;
        count -= n;
    }
    if (ahci_cmd(p, ATA_CMD_FLUSH_EXT, 0, 0, 0, 0) != 0) {
        irq_restore(flags);
        return -1;
    }
    irq_restore(flags);
    return 0;
}

static int ahci_identify(struct ahci_port *p, u16 *info)
{
    memset(g_dma, 0, BLK_SECTOR_SIZE);
    dma_barrier();
    if (ahci_cmd(p, ATA_CMD_IDENTIFY, 0, 1, 0, 1) != 0)
        return -1;
    dma_barrier();
    memcpy(info, g_dma, 512);
    return 0;
}

static void ahci_register_port(int port, const u16 *info)
{
    struct ahci_port *p = &g_ports[port];
    u64 sectors = (u64)info[100] | ((u64)info[101] << 16) |
                  ((u64)info[102] << 32) | ((u64)info[103] << 48);
    if (sectors == 0)
        sectors = (u64)info[60] | ((u64)info[61] << 16);
    if (sectors == 0) {
        kprintf("[warn] ahci: port %d: reports zero sectors\n", port);
        return;
    }
    char model[41];
    for (int i = 0; i < 20; i++) {
        model[i * 2] = (char)(info[27 + i] >> 8);
        model[i * 2 + 1] = (char)(info[27 + i] & 0xFF);
    }
    model[40] = '\0';
    for (int i = 39; i >= 0 && (model[i] == ' ' || model[i] == '\0'); i--)
        model[i] = '\0';

    struct blockdev *bd = &g_devs[port];
    memset(bd, 0, sizeof(*bd));
    bd->name[0] = 'a';
    bd->name[1] = 'h';
    bd->name[2] = 'c';
    bd->name[3] = 'i';
    bd->name[4] = (char)('0' + port);
    bd->name[5] = '\0';
    bd->sector_size = BLK_SECTOR_SIZE;
    bd->sector_count = sectors;
    bd->read = ahci_read;
    bd->write = ahci_write;
    bd->priv = p;
    p->dev = bd;
    blk_register(bd);
    kprintf("[ ok ] ahci: port %d: %s (%llu sectors)\n", port, model, sectors);
}

void ahci_probe(void)
{
    u8 bus, dev, fn;
    if (pci_find_class(0x01, 0x06, 0x01, &bus, &dev, &fn) != 0)
        return;

    u16 cmd = pci_read16(bus, dev, fn, 0x04);
    cmd |= (1u << 1) | (1u << 2); /* memory space + bus master */
    pci_write16(bus, dev, fn, 0x04, cmd);

    u32 bar5 = pci_read32(bus, dev, fn, 0x24) & ~0xFFFu;
    if (!bar5) {
        kprintf("[warn] ahci: controller has no ABAR\n");
        return;
    }
    for (u64 i = 0; i < AHCI_MMIO_SIZE / PAGE_SIZE; i++) {
        if (!paging_map(paging_kernel_pml4(), AHCI_MMIO_BASE + i * PAGE_SIZE,
                        (u64)bar5 + i * PAGE_SIZE,
                        PTE_RW | PTE_PCD | PTE_PWT)) {
            kprintf("[warn] ahci: cannot map ABAR 0x%08x\n", bar5);
            return;
        }
    }
    g_mmio = (volatile u32 *)AHCI_MMIO_BASE;

    g_dma_phys = pmm_alloc_frames(1);
    if (!g_dma_phys) {
        kprintf("[warn] ahci: no DMA buffer available\n");
        return;
    }
    g_dma = (u8 *)phys_to_virt(g_dma_phys);
    memset(g_dma, 0, PAGE_SIZE);

    u32 cap = hba_read(HBA_CAP);
    u32 pi = hba_read(HBA_PI);
    int nports = (int)(cap & 0x1Fu) + 1;
    if (nports > AHCI_MAX_PORTS)
        nports = AHCI_MAX_PORTS;
    kprintf("[ ok ] ahci: controller %04x:%04x at %02x:%02x.%u, ABAR 0x%08x, %d port(s), ports 0x%08x\n",
            pci_read16(bus, dev, fn, 0x00), pci_read16(bus, dev, fn, 0x02),
            bus, dev, fn, bar5, nports, pi);

    hba_write(HBA_GHC, hba_read(HBA_GHC) | GHC_AE);

    int found = 0;
    for (int port = 0; port < nports; port++) {
        if (!(pi & (1u << port)))
            continue;
        u32 base = HBA_PORT_BASE + (u32)port * HBA_PORT_STRIDE;
        u32 ssts = hba_read(base + PX_SSTS);
        if ((ssts & 0x0Fu) != 0x03u)
            continue; /* no device / no communication */

        hba_write(base + PX_CMD, hba_read(base + PX_CMD) & ~(PXCMD_ST | PXCMD_FRE));
        (void)ahci_wait_ready(base);

        u64 frame = pmm_alloc_frames(1);
        if (!frame) {
            kprintf("[warn] ahci: port %d: no command memory\n", port);
            continue;
        }
        memset(phys_to_virt(frame), 0, PAGE_SIZE);
        struct ahci_port *p = &g_ports[port];
        memset(p, 0, sizeof(*p));
        p->port = (u8)port;
        p->clb_phys = (u32)frame;
        p->ct_phys = (u32)(frame + 1280);

        hba_write(base + PX_CLB, p->clb_phys);
        hba_write(base + PX_CLBU, 0);
        hba_write(base + PX_FB, (u32)(frame + 1024));
        hba_write(base + PX_FBU, 0);
        hba_write(base + PX_IE, 0);
        hba_write(base + PX_IS, 0xFFFFFFFFu);
        hba_write(base + PX_SERR, 0xFFFFFFFFu);
        hba_write(base + PX_CMD, PXCMD_SUD | PXCMD_POD | PXCMD_FRE);
        dma_barrier();
        hba_write(base + PX_CMD, hba_read(base + PX_CMD) | PXCMD_ST);
        (void)ahci_wait_ready(base);

        u16 info[256];
        u64 flags = irq_save();
        int ok = ahci_identify(p, info);
        irq_restore(flags);
        if (ok != 0) {
            kprintf("[warn] ahci: port %d: IDENTIFY failed\n", port);
            continue;
        }
        ahci_register_port(port, info);
        found++;
    }
    if (!found)
        kprintf("[warn] ahci: controller present but no disk attached\n");
}
