/* SPDX-License-Identifier: GPL-2.0-only */
#include "net.h"
#include "pci.h"
#include "io.h"
#include "pmm.h"
#include "paging.h"
#include "layout.h"
#include "pit.h"
#include "printf.h"
#include "string.h"

/* ------------------------------------------------------------------ */
/* e1000 (82540EM) register and descriptor definitions                */
/* ------------------------------------------------------------------ */

#define E1000_CTRL   0x0000
#define E1000_STATUS 0x0008
#define E1000_EERD   0x0014
#define E1000_ICR    0x00C0
#define E1000_IMC    0x00D8
#define E1000_RCTL   0x0100
#define E1000_TCTL   0x0400
#define E1000_TIPG   0x0410
#define E1000_RDBAL  0x2800
#define E1000_RDBAH  0x2804
#define E1000_RDLEN  0x2808
#define E1000_RDH    0x2810
#define E1000_RDT    0x2818
#define E1000_TDBAL  0x3800
#define E1000_TDBAH  0x3804
#define E1000_TDLEN  0x3808
#define E1000_TDH    0x3810
#define E1000_TDT    0x3818
#define E1000_MTA    0x5200
#define E1000_RAL    0x5400
#define E1000_RAH    0x5404

#define E1000_CTRL_SLU  (1u << 6)
#define E1000_CTRL_RST  (1u << 26)
#define E1000_STATUS_LU (1u << 1)

#define E1000_RCTL_EN     (1u << 1)
#define E1000_RCTL_SBP    (1u << 2)
#define E1000_RCTL_UPE    (1u << 3)
#define E1000_RCTL_MPE    (1u << 4)
#define E1000_RCTL_BAM    (1u << 15)
#define E1000_RCTL_SECRC  (1u << 26)
#define E1000_RCTL_BSIZE_2048 (0u << 16)

#define E1000_TCTL_EN    (1u << 1)
#define E1000_TCTL_PSP   (1u << 3)
#define E1000_TCTL_CT    (0x10u << 4)
#define E1000_TCTL_COLD  (0x40u << 12)

#define RX_DESC_COUNT 8
#define TX_DESC_COUNT 8
#define NET_FRAME_MAX 2048

/* Low kernel virtual window used to map the PCI MMIO BAR. */

struct rx_desc {
    u64 addr;
    u16 length;
    u16 csum;
    u8 status;
    u8 errors;
    u16 special;
} __attribute__((packed));

struct tx_desc {
    u64 addr;
    u16 length;
    u8 cso;
    u8 cmd;
    u8 status;
    u8 css;
    u16 special;
} __attribute__((packed));

#define RX_STATUS_DD 0x01
#define TX_CMD_EOP   0x01
#define TX_CMD_IFCS  0x02
#define TX_CMD_RS    0x08
#define TX_STATUS_DD 0x01

static volatile u32 *g_mmio;
static u8 g_bus, g_dev, g_fn;
static u8 g_mac[6];
static int g_nic_up;
static int g_link_up;
enum { NIC_NONE = 0, NIC_E1000 = 1, NIC_RTL8139 = 2, NIC_E1000E = 3,
       NIC_VIRTIO_NET = 4 };
static int g_nic_kind;
static const char *g_nic_name = "none";

static struct rx_desc *g_rx_desc;
static struct tx_desc *g_tx_desc;
static u64 g_rx_buf_phys[RX_DESC_COUNT];
static u64 g_tx_buf_phys;
static u32 g_rx_next;
static u32 g_tx_tail;
static u32 g_rx_packets;
static u32 g_tx_packets;

static inline u32 mmio_read(u32 reg)
{
    return g_mmio[reg >> 2];
}

static inline void mmio_write(u32 reg, u32 val)
{
    g_mmio[reg >> 2] = val;
}

/* ------------------------------------------------------------------ */
/* Network configuration                                               */
/* ------------------------------------------------------------------ */

static u32 g_ip;
static u32 g_mask;
static u32 g_gw;
static u32 g_dns;

static u16 rd16(const u8 *p)
{
    return (u16)(((u16)p[0] << 8) | p[1]);
}

static u32 rd32(const u8 *p)
{
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}

static void wr16(u8 *p, u16 v)
{
    p[0] = (u8)(v >> 8);
    p[1] = (u8)v;
}

static void wr32(u8 *p, u32 v)
{
    p[0] = (u8)(v >> 24);
    p[1] = (u8)(v >> 16);
    p[2] = (u8)(v >> 8);
    p[3] = (u8)v;
}

static void ip_to_str(u32 ip, char *out)
{
    static char tmp[16];
    int pos = 0;
    for (int i = 3; i >= 0; i--) {
        u32 part = (ip >> (i * 8)) & 0xFF;
        if (part >= 100) {
            tmp[pos++] = (char)('0' + part / 100);
            tmp[pos++] = (char)('0' + (part / 10) % 10);
            tmp[pos++] = (char)('0' + part % 10);
        } else if (part >= 10) {
            tmp[pos++] = (char)('0' + part / 10);
            tmp[pos++] = (char)('0' + part % 10);
        } else {
            tmp[pos++] = (char)('0' + part);
        }
        if (i > 0)
            tmp[pos++] = '.';
    }
    tmp[pos] = '\0';
    strcpy(out, tmp);
}

static u32 sum16_add(u32 sum, const u8 *p, u32 len)
{
    while (len >= 2) {
        sum += ((u32)p[0] << 8) | p[1];
        p += 2;
        len -= 2;
    }
    if (len)
        sum += (u32)p[0] << 8;
    return sum;
}

static u16 sum16_finish(u32 sum)
{
    while (sum >> 16)
        sum = (sum & 0xFFFFu) + (sum >> 16);
    return (u16)~sum;
}

static u16 csum16(const u8 *data, u32 len)
{
    return sum16_finish(sum16_add(0, data, len));
}

/* ------------------------------------------------------------------ */
/* e1000 driver                                                        */
/* ------------------------------------------------------------------ */

static int eeprom_read(u8 addr, u16 *out)
{
    mmio_write(E1000_EERD, ((u32)addr << 8) | 1u);
    for (int i = 0; i < 10000; i++) {
        u32 v = mmio_read(E1000_EERD);
        if (v & 2u) {
            *out = (u16)(v >> 16);
            return 0;
        }
    }
    return -1;
}

static int e1000_rx_frame(u8 *buf, u16 *out_len)
{
    if (!g_nic_up)
        return 0;
    struct rx_desc *d = &g_rx_desc[g_rx_next];
    if (!(d->status & RX_STATUS_DD))
        return 0;
    u16 len = d->length;
    if (len > NET_FRAME_MAX)
        len = NET_FRAME_MAX;
    memcpy(buf, (const void *)phys_to_virt(d->addr), len);
    d->status = 0;
    __asm__ volatile("" ::: "memory");
    mmio_write(E1000_RDT, g_rx_next);
    g_rx_next = (g_rx_next + 1) % RX_DESC_COUNT;
    g_rx_packets++;
    *out_len = len;
    return 1;
}

static int e1000_tx_frame(const u8 *frame, u16 len)
{
    static u8 tx_used[TX_DESC_COUNT];
    if (!g_nic_up || len < 14 || len > 1514)
        return -1;
    u32 slot = g_tx_tail;
    struct tx_desc *d = &g_tx_desc[slot];
    if (tx_used[slot]) {
        /* A descriptor from an earlier lap is still owned by the NIC until
         * it raises DD; wait for that before overwriting it. */
        int done = 0;
        for (int i = 0; i < 1000000; i++) {
            if (d->status & TX_STATUS_DD) {
                done = 1;
                break;
            }
            __asm__ volatile("pause");
        }
        if (!done)
            return -1;
    }
    memcpy((void *)phys_to_virt(g_tx_buf_phys), frame, len);
    d->addr = g_tx_buf_phys;
    d->length = len;
    d->cso = 0;
    d->cmd = TX_CMD_EOP | TX_CMD_IFCS | TX_CMD_RS;
    d->status = 0;
    d->css = 0;
    d->special = 0;
    __asm__ volatile("" ::: "memory");
    tx_used[slot] = 1;
    g_tx_tail = (slot + 1) % TX_DESC_COUNT;
    mmio_write(E1000_TDT, g_tx_tail);
    for (int i = 0; i < 1000000; i++) {
        if (d->status & TX_STATUS_DD)
            break;
        __asm__ volatile("pause");
    }
    g_tx_packets++;
    return 0;
}


/* ------------------------------------------------------------------ */
/* RTL8139 driver (PCI 10ec:8139, I/O port BAR0)                       */
/* ------------------------------------------------------------------ */

#define RTL_RX_RING 8192u

static u16 g_rtl_io;
static u8 *g_rtl_rx_buf;
static u64 g_rtl_rx_phys;
static u32 g_rtl_rx_offset;
static u8 *g_rtl_tx_buf[4];
static u64 g_rtl_tx_phys[4];
static u8 g_rtl_tx_used[4];
static u32 g_rtl_tx_next;

static int rtl_rx_frame(u8 *buf, u16 *out_len)
{
    if (!g_nic_up || g_nic_kind != NIC_RTL8139)
        return 0;
    for (int guard = 0; guard < 8; guard++) {
        u32 off = g_rtl_rx_offset;
        const u8 *h = g_rtl_rx_buf + off;
        u16 status = (u16)(h[0] | ((u16)h[1] << 8));
        u16 len = (u16)(h[2] | ((u16)h[3] << 8));
        if (!(status & 0x0001) || len < 4)
            return 0; /* no complete packet at the read pointer */
        u32 next = (off + 4u + (u32)len + 3u) & ~3u;
        if (next >= RTL_RX_RING)
            next -= RTL_RX_RING;
        u16 flen = (u16)(len - 4);
        if (flen > NET_FRAME_MAX)
            flen = NET_FRAME_MAX;
        memcpy(buf, h + 4, flen);
        g_rtl_rx_offset = next;
        outw((u16)(g_rtl_io + 0x38), (u16)(next - 16u));
        g_rx_packets++;
        *out_len = flen;
        return 1;
    }
    return 0;
}

static int rtl_tx_frame(const u8 *frame, u16 len)
{
    if (!g_nic_up || g_nic_kind != NIC_RTL8139 || len < 14 || len > 1514)
        return -1;
    u32 slot = g_rtl_tx_next;
    u16 st_port = (u16)(g_rtl_io + 0x10 + slot * 4);
    if (g_rtl_tx_used[slot]) {
        int ready = 0;
        for (int i = 0; i < 1000000; i++) {
            if (inl(st_port) & 0x2000u) {
                ready = 1;
                break;
            }
            __asm__ volatile("pause");
        }
        if (!ready)
            return -1;
    }
    u16 total = len < 60 ? 60 : len;
    memcpy(g_rtl_tx_buf[slot], frame, len);
    if (total > len)
        memset(g_rtl_tx_buf[slot] + len, 0, (u32)(total - len));
    outl((u16)(g_rtl_io + 0x20 + slot * 4), (u32)g_rtl_tx_phys[slot]);
    __asm__ volatile("" ::: "memory");
    /* Clearing the OWN bit hands the descriptor to the NIC. */
    outl(st_port, (u32)total);
    int sent = 0;
    for (int i = 0; i < 1000000; i++) {
        if (inl(st_port) & 0x2000u) {
            sent = 1;
            break;
        }
        __asm__ volatile("pause");
    }
    if (!sent)
        return -1;
    g_rtl_tx_used[slot] = 1;
    g_rtl_tx_next = (slot + 1) & 3u;
    g_tx_packets++;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Virtio-net driver (PCI 1af4:1000, legacy virtio-pci I/O BAR)        */
/* ------------------------------------------------------------------ */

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
#define VIRTIO_NET_F_MAC        (1u << 5)

#define VRING_DESC_F_WRITE 2u
#define VRING_ALIGN        4096u
#define VNET_RX_COUNT      8
#define VNET_TX_COUNT      8
#define VNET_BUF_SIZE      2048
#define VNET_HDR_LEN       10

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

struct virtio_net_state {
    u16 io;
    u16 qnum;
    u8 *rx_ring;
    u8 *tx_ring;
    u64 rx_ring_phys;
    u64 tx_ring_phys;
    u8 *rx_bufs;
    u8 *tx_bufs;
    u64 rx_bufs_phys;
    u64 tx_bufs_phys;
    struct vring_desc *rx_desc;
    struct vring_desc *tx_desc;
    volatile u16 *rx_avail_idx;
    volatile u16 *rx_avail_ring;
    volatile u16 *rx_used_idx;
    volatile struct vring_used_elem *rx_used_ring;
    volatile u16 *tx_avail_idx;
    volatile u16 *tx_avail_ring;
    volatile u16 *tx_used_idx;
    volatile struct vring_used_elem *tx_used_ring;
    u16 rx_seen;
    u16 tx_seen;
    u32 tx_next;
};

static struct virtio_net_state g_vnet;

static void vnet_barrier(void)
{
    __asm__ volatile("mfence" ::: "memory");
}

static u32 vnet_used_offset(u16 num)
{
    u64 off = 16ull * num + 4ull + 2ull * num;
    off = (off + VRING_ALIGN - 1ull) & ~(u64)(VRING_ALIGN - 1u);
    return (u32)off;
}

static u32 vnet_ring_bytes(u16 num)
{
    u64 total = (u64)vnet_used_offset(num) + 4ull + 8ull * num;
    return (u32)((total + PAGE_SIZE - 1u) & ~(u64)(PAGE_SIZE - 1u));
}

static int vnet_queue_setup(int q, u16 io, u16 *out_num, u8 **out_ring,
                            u64 *out_phys)
{
    outw((u16)(io + VIRTIO_IO_QUEUE_SEL), (u16)q);
    u16 num = inw((u16)(io + VIRTIO_IO_QUEUE_NUM));
    if (num < 8 || num > 256) {
        kprintf("[warn] net: virtio-net queue %d has invalid size %u\n", q, num);
        return -1;
    }
    u32 bytes = vnet_ring_bytes(num);
    u32 pages = (bytes + PAGE_SIZE - 1u) / PAGE_SIZE;
    u64 phys = pmm_alloc_frames(pages);
    if (!phys) {
        kprintf("[warn] net: out of frames for virtio-net queue %d\n", q);
        return -1;
    }
    u8 *ring = (u8 *)phys_to_virt(phys);
    memset(ring, 0, pages * PAGE_SIZE);
    outl((u16)(io + VIRTIO_IO_QUEUE_PFN), (u32)(phys >> 12));
    *out_num = num;
    *out_ring = ring;
    *out_phys = phys;
    return 0;
}

static void vnet_rx_setup(void)
{
    u16 num = g_vnet.qnum;
    u32 used_off = vnet_used_offset(num);
    u8 *avail = g_vnet.rx_ring + 16u * num;
    u8 *used = g_vnet.rx_ring + used_off;
    g_vnet.rx_desc = (struct vring_desc *)g_vnet.rx_ring;
    g_vnet.rx_avail_idx = (volatile u16 *)(avail + 2);
    g_vnet.rx_avail_ring = (volatile u16 *)(avail + 4);
    g_vnet.rx_used_idx = (volatile u16 *)(used + 2);
    g_vnet.rx_used_ring = (volatile struct vring_used_elem *)(used + 4);
    for (u32 i = 0; i < VNET_RX_COUNT; i++) {
        struct vring_desc *d = &g_vnet.rx_desc[i];
        d->addr = g_vnet.rx_bufs_phys + (u64)i * VNET_BUF_SIZE;
        d->len = VNET_BUF_SIZE;
        d->flags = VRING_DESC_F_WRITE;
        d->next = 0;
        g_vnet.rx_avail_ring[i] = (u16)i;
    }
    g_vnet.rx_seen = 0;
    vnet_barrier();
    *g_vnet.rx_avail_idx = (u16)VNET_RX_COUNT;
    vnet_barrier();
}

static void vnet_tx_setup(void)
{
    u16 num = g_vnet.qnum;
    u32 used_off = vnet_used_offset(num);
    u8 *avail = g_vnet.tx_ring + 16u * num;
    u8 *used = g_vnet.tx_ring + used_off;
    g_vnet.tx_desc = (struct vring_desc *)g_vnet.tx_ring;
    g_vnet.tx_avail_idx = (volatile u16 *)(avail + 2);
    g_vnet.tx_avail_ring = (volatile u16 *)(avail + 4);
    g_vnet.tx_used_idx = (volatile u16 *)(used + 2);
    g_vnet.tx_used_ring = (volatile struct vring_used_elem *)(used + 4);
    g_vnet.tx_seen = 0;
    g_vnet.tx_next = 0;
    vnet_barrier();
}

static int virtio_rx_frame(u8 *buf, u16 *out_len)
{
    if (!g_nic_up || g_nic_kind != NIC_VIRTIO_NET)
        return 0;
    if (*g_vnet.rx_used_idx == g_vnet.rx_seen)
        return 0;
    vnet_barrier();
    u16 idx = (u16)(g_vnet.rx_seen % g_vnet.qnum);
    u32 id = g_vnet.rx_used_ring[idx].id;
    u32 ulen = g_vnet.rx_used_ring[idx].len;
    g_vnet.rx_seen++;
    int ok = 0;
    if (id < VNET_RX_COUNT) {
        if (ulen > VNET_HDR_LEN && ulen <= VNET_BUF_SIZE) {
            u16 flen = (u16)(ulen - VNET_HDR_LEN);
            if (flen > NET_FRAME_MAX)
                flen = NET_FRAME_MAX;
            memcpy(buf, g_vnet.rx_bufs + id * VNET_BUF_SIZE + VNET_HDR_LEN,
                   flen);
            *out_len = flen;
            g_rx_packets++;
            ok = 1;
        }
        u16 aidx = *g_vnet.rx_avail_idx;
        g_vnet.rx_avail_ring[aidx % g_vnet.qnum] = (u16)id;
        vnet_barrier();
        *g_vnet.rx_avail_idx = (u16)(aidx + 1);
        vnet_barrier();
    }
    return ok;
}

static int virtio_tx_frame(const u8 *frame, u16 len)
{
    if (!g_nic_up || g_nic_kind != NIC_VIRTIO_NET || len < 14 || len > 1514)
        return -1;
    u32 slot = g_vnet.tx_next;
    u8 *b = g_vnet.tx_bufs + (u64)slot * VNET_BUF_SIZE;
    memset(b, 0, VNET_HDR_LEN);
    memcpy(b + VNET_HDR_LEN, frame, len);
    struct vring_desc *d = &g_vnet.tx_desc[slot];
    d->addr = g_vnet.tx_bufs_phys + (u64)slot * VNET_BUF_SIZE;
    d->len = VNET_HDR_LEN + len;
    d->flags = 0;
    d->next = 0;
    u16 aidx = *g_vnet.tx_avail_idx;
    g_vnet.tx_avail_ring[aidx % g_vnet.qnum] = (u16)slot;
    vnet_barrier();
    *g_vnet.tx_avail_idx = (u16)(aidx + 1);
    vnet_barrier();
    outw((u16)(g_vnet.io + VIRTIO_IO_QUEUE_NOTIFY), 1);
    int done = 0;
    for (u32 i = 0; i < 2000000u; i++) {
        if (*g_vnet.tx_used_idx != g_vnet.tx_seen) {
            done = 1;
            break;
        }
        __asm__ volatile("pause");
    }
    if (!done) {
        kprintf("[warn] net: virtio-net transmit timed out\n");
        return -1;
    }
    vnet_barrier();
    g_vnet.tx_seen++;
    g_vnet.tx_next = (slot + 1u) % VNET_TX_COUNT;
    g_tx_packets++;
    return 0;
}

static int virtio_net_init(void)
{
    u8 bus = 0, dev = 0, fn = 0;
    if (pci_find(0x1AF4, 0x1000, &bus, &dev, &fn) != 0)
        return -1;
    u16 cmd = pci_read16(bus, dev, fn, 0x04);
    cmd |= (1u << 0) | (1u << 2); /* I/O space + bus master */
    pci_write16(bus, dev, fn, 0x04, cmd);
    u32 bar0 = pci_read32(bus, dev, fn, 0x10);
    if (!(bar0 & 1u)) {
        kprintf("[warn] net: virtio-net BAR0 is not an I/O BAR (0x%08x)\n", bar0);
        return -1;
    }
    u16 io = (u16)(bar0 & ~0x3u);
    memset(&g_vnet, 0, sizeof(g_vnet));
    g_vnet.io = io;

    outb((u16)(io + VIRTIO_IO_STATUS), 0); /* reset */
    for (int i = 0; i < 1000; i++)
        __asm__ volatile("pause");
    outb((u16)(io + VIRTIO_IO_STATUS), VIRTIO_STATUS_ACK);
    outb((u16)(io + VIRTIO_IO_STATUS), VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER);

    u32 feats = inl((u16)(io + VIRTIO_IO_DEV_FEATURES));
    u32 guest = feats & VIRTIO_NET_F_MAC;
    outl((u16)(io + VIRTIO_IO_GUEST_FEATURES), guest);

    u16 rx_num = 0, tx_num = 0;
    u8 *rx_ring = 0, *tx_ring = 0;
    u64 rx_ring_phys = 0, tx_ring_phys = 0;
    if (vnet_queue_setup(0, io, &rx_num, &rx_ring, &rx_ring_phys) != 0)
        return -1;
    if (vnet_queue_setup(1, io, &tx_num, &tx_ring, &tx_ring_phys) != 0)
        return -1;
    if (rx_num != tx_num) {
        kprintf("[warn] net: virtio-net queue sizes differ (%u/%u)\n", rx_num, tx_num);
        return -1;
    }
    g_vnet.qnum = rx_num;
    g_vnet.rx_ring = rx_ring;
    g_vnet.tx_ring = tx_ring;
    g_vnet.rx_ring_phys = rx_ring_phys;
    g_vnet.tx_ring_phys = tx_ring_phys;

    u32 buf_pages = (u32)(VNET_RX_COUNT * VNET_BUF_SIZE) / PAGE_SIZE;
    g_vnet.rx_bufs_phys = pmm_alloc_frames(buf_pages);
    g_vnet.tx_bufs_phys = pmm_alloc_frames(buf_pages);
    if (!g_vnet.rx_bufs_phys || !g_vnet.tx_bufs_phys) {
        kprintf("[warn] net: out of frames for virtio-net buffers\n");
        return -1;
    }
    g_vnet.rx_bufs = (u8 *)phys_to_virt(g_vnet.rx_bufs_phys);
    g_vnet.tx_bufs = (u8 *)phys_to_virt(g_vnet.tx_bufs_phys);
    memset(g_vnet.rx_bufs, 0, buf_pages * PAGE_SIZE);
    memset(g_vnet.tx_bufs, 0, buf_pages * PAGE_SIZE);

    vnet_rx_setup();
    vnet_tx_setup();
    for (int i = 0; i < 6; i++)
        g_mac[i] = inb((u16)(io + VIRTIO_IO_CONFIG + i));
    outb((u16)(io + VIRTIO_IO_STATUS),
         VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER | VIRTIO_STATUS_DRIVER_OK);

    g_bus = bus;
    g_dev = dev;
    g_fn = fn;
    g_nic_kind = NIC_VIRTIO_NET;
    g_nic_name = "virtio-net";
    g_link_up = 1;
    g_nic_up = 1;
    kprintf("[ ok ] net: %s at %02x:%02x.%u, mac %02x:%02x:%02x:%02x:%02x:%02x, link %s\n",
            g_nic_name, g_bus, g_dev, g_fn, g_mac[0], g_mac[1], g_mac[2], g_mac[3],
            g_mac[4], g_mac[5], g_link_up ? "up" : "down");
    return 0;
}

static int nic_rx_frame(u8 *buf, u16 *out_len)
{
    if (g_nic_kind == NIC_RTL8139)
        return rtl_rx_frame(buf, out_len);
    if (g_nic_kind == NIC_VIRTIO_NET)
        return virtio_rx_frame(buf, out_len);
    return e1000_rx_frame(buf, out_len);
}

static int nic_tx_frame(const u8 *frame, u16 len)
{
    if (g_nic_kind == NIC_RTL8139)
        return rtl_tx_frame(frame, len);
    if (g_nic_kind == NIC_VIRTIO_NET)
        return virtio_tx_frame(frame, len);
    return e1000_tx_frame(frame, len);
}


static void network_pump(void);

static int e1000_init(void)
{
    /* 8086:100E is the 82540EM (e1000); 8086:10D3 is the 82574L (e1000e).
     * Both share the legacy descriptor rings and register offsets used
     * here; the e1000e reads its MAC from RAL/RAH rather than the EEPROM. */
    u16 dev_id = 0x100E;
    if (pci_find(0x8086, 0x100E, &g_bus, &g_dev, &g_fn) != 0) {
        if (pci_find(0x8086, 0x10D3, &g_bus, &g_dev, &g_fn) != 0)
            return -1;
        dev_id = 0x10D3;
    }
    int is_1000e = (dev_id == 0x10D3);

    u16 cmd = pci_read16(g_bus, g_dev, g_fn, 0x04);
    cmd |= (1u << 1) | (1u << 2); /* memory space + bus master */
    pci_write16(g_bus, g_dev, g_fn, 0x04, cmd);
    u32 bar0 = pci_read32(g_bus, g_dev, g_fn, 0x10) & ~0xFu;
    /* Map the e1000 MMIO BAR (the registers we use span 0x0000..0x5408) at a
     * dedicated uncached kernel virtual address. */
    for (u64 i = 0; i < 8; i++) {
        if (!paging_map(paging_kernel_pml4(), PCI_MMIO_BASE + i * PAGE_SIZE,
                        (u64)bar0 + i * PAGE_SIZE, PTE_RW | PTE_PCD | PTE_PWT)) {
            kprintf("[warn] net: cannot map e1000 MMIO BAR 0x%08x\n", bar0);
            return -1;
        }
    }
    g_mmio = (volatile u32 *)PCI_MMIO_BASE;

    mmio_write(E1000_IMC, 0xFFFFFFFFu);
    (void)mmio_read(E1000_ICR);

    /* Reset the device and wait for the reset bit to self-clear. */
    mmio_write(E1000_CTRL, mmio_read(E1000_CTRL) | E1000_CTRL_RST);
    for (int i = 0; i < 10000; i++) {
        if (!(mmio_read(E1000_CTRL) & E1000_CTRL_RST))
            break;
        io_wait();
    }
    mmio_write(E1000_CTRL, mmio_read(E1000_CTRL) | E1000_CTRL_SLU);

    /* MAC address: EEPROM words 0..2 on e1000, RAL/RAH on e1000e,
     * falling back to the other source. */
    u16 w0 = 0, w1 = 0, w2 = 0;
    int have_rom = (eeprom_read(0, &w0) == 0 && eeprom_read(1, &w1) == 0 &&
                    eeprom_read(2, &w2) == 0);
    if (have_rom && !is_1000e) {
        g_mac[0] = (u8)w0;
        g_mac[1] = (u8)(w0 >> 8);
        g_mac[2] = (u8)w1;
        g_mac[3] = (u8)(w1 >> 8);
        g_mac[4] = (u8)w2;
        g_mac[5] = (u8)(w2 >> 8);
    } else {
        u32 ral = mmio_read(E1000_RAL);
        u32 rah = mmio_read(E1000_RAH);
        g_mac[0] = (u8)ral;
        g_mac[1] = (u8)(ral >> 8);
        g_mac[2] = (u8)(ral >> 16);
        g_mac[3] = (u8)(ral >> 24);
        g_mac[4] = (u8)rah;
        g_mac[5] = (u8)(rah >> 8);
    }

    /* Wait briefly for the link to come up. */
    g_link_up = 0;
    for (int i = 0; i < 20000; i++) {
        if (mmio_read(E1000_STATUS) & E1000_STATUS_LU) {
            g_link_up = 1;
            break;
        }
        io_wait();
    }

    /* Receive ring. */
    u64 rx_desc_phys = pmm_alloc_frame();
    g_rx_desc = (struct rx_desc *)phys_to_virt(rx_desc_phys);
    memset(g_rx_desc, 0, PAGE_SIZE);
    for (u32 i = 0; i < RX_DESC_COUNT; i++) {
        g_rx_buf_phys[i] = pmm_alloc_frame();
        if (!g_rx_buf_phys[i]) {
            kprintf("[warn] net: out of frames for the receive ring\n");
            return -1;
        }
        g_rx_desc[i].addr = g_rx_buf_phys[i];
        g_rx_desc[i].status = 0;
    }
    g_rx_next = 0;

    /* Transmit ring. */
    u64 tx_desc_phys = pmm_alloc_frame();
    g_tx_desc = (struct tx_desc *)phys_to_virt(tx_desc_phys);
    memset(g_tx_desc, 0, PAGE_SIZE);
    g_tx_buf_phys = pmm_alloc_frame();
    if (!g_tx_buf_phys) {
        kprintf("[warn] net: out of frames for the transmit ring\n");
        return -1;
    }
    g_tx_tail = 0;

    /* Clear the multicast table and program our unicast address. */
    for (u32 i = 0; i < 128; i++)
        mmio_write(E1000_MTA + i * 4, 0);
    mmio_write(E1000_RAL, (u32)g_mac[0] | ((u32)g_mac[1] << 8) |
                              ((u32)g_mac[2] << 16) | ((u32)g_mac[3] << 24));
    mmio_write(E1000_RAH, (u32)g_mac[4] | ((u32)g_mac[5] << 8) | (1u << 31));

    mmio_write(E1000_RDBAL, (u32)rx_desc_phys);
    mmio_write(E1000_RDBAH, (u32)(rx_desc_phys >> 32));
    mmio_write(E1000_RDLEN, RX_DESC_COUNT * (u32)sizeof(struct rx_desc));
    mmio_write(E1000_RDH, 0);
    mmio_write(E1000_RDT, RX_DESC_COUNT - 1);

    mmio_write(E1000_TDBAL, (u32)tx_desc_phys);
    mmio_write(E1000_TDBAH, (u32)(tx_desc_phys >> 32));
    mmio_write(E1000_TDLEN, TX_DESC_COUNT * (u32)sizeof(struct tx_desc));
    mmio_write(E1000_TDH, 0);
    mmio_write(E1000_TDT, 0);

    mmio_write(E1000_TIPG, 0x0060200Au);
    mmio_write(E1000_TCTL, E1000_TCTL_EN | E1000_TCTL_PSP | E1000_TCTL_CT |
                               E1000_TCTL_COLD);
    mmio_write(E1000_RCTL, E1000_RCTL_EN | E1000_RCTL_SBP | E1000_RCTL_UPE |
                               E1000_RCTL_MPE | E1000_RCTL_BAM |
                               E1000_RCTL_SECRC | E1000_RCTL_BSIZE_2048);
    (void)mmio_read(E1000_STATUS);

    g_nic_kind = is_1000e ? NIC_E1000E : NIC_E1000;
    g_nic_name = is_1000e ? "e1000e" : "e1000";
    g_nic_up = 1;
    kprintf("[ ok ] net: %s at %02x:%02x.%u, mac %02x:%02x:%02x:%02x:%02x:%02x, link %s\n",
            g_nic_name, g_bus, g_dev, g_fn, g_mac[0], g_mac[1], g_mac[2], g_mac[3],
            g_mac[4], g_mac[5], g_link_up ? "up" : "down");
    return 0;
}

static int rtl8139_init(void)
{
    u8 bus = 0, dev = 0, fn = 0;
    if (pci_find(0x10EC, 0x8139, &bus, &dev, &fn) != 0)
        return -1;
    u16 cmd = pci_read16(bus, dev, fn, 0x04);
    cmd |= (1u << 0) | (1u << 2); /* I/O space + bus master */
    pci_write16(bus, dev, fn, 0x04, cmd);
    u32 bar0 = pci_read32(bus, dev, fn, 0x10);
    if (!(bar0 & 1u)) {
        kprintf("[warn] net: rtl8139 BAR0 is not an I/O BAR (0x%08x)\n", bar0);
        return -1;
    }
    u16 io = (u16)(bar0 & ~0x3u);

    outb((u16)(io + 0x52), 0x00); /* Config1: power on */
    outb((u16)(io + 0x37), 0x10); /* Cmd: reset */
    int reset_done = 0;
    for (int i = 0; i < 100000; i++) {
        if (!(inb((u16)(io + 0x37)) & 0x10)) {
            reset_done = 1;
            break;
        }
        io_wait();
    }
    if (!reset_done) {
        kprintf("[warn] net: rtl8139 reset timed out\n");
        return -1;
    }
    for (int i = 0; i < 6; i++)
        g_mac[i] = inb((u16)(io + i));
    for (int i = 0; i < 8; i++)
        outb((u16)(io + 0x08 + i), 0xFF); /* MAR: accept multicast */

    u64 rx_phys = pmm_alloc_frames(3);
    if (!rx_phys) {
        kprintf("[warn] net: out of frames for the rtl8139 receive ring\n");
        return -1;
    }
    g_rtl_rx_phys = rx_phys;
    g_rtl_rx_buf = (u8 *)phys_to_virt(rx_phys);
    memset(g_rtl_rx_buf, 0, 3 * PAGE_SIZE);
    for (int i = 0; i < 4; i++) {
        g_rtl_tx_phys[i] = pmm_alloc_frame();
        if (!g_rtl_tx_phys[i]) {
            kprintf("[warn] net: out of frames for rtl8139 transmit buffers\n");
            return -1;
        }
        g_rtl_tx_buf[i] = (u8 *)phys_to_virt(g_rtl_tx_phys[i]);
        g_rtl_tx_used[i] = 0;
    }
    g_rtl_rx_offset = 0;
    g_rtl_tx_next = 0;

    outl((u16)(io + 0x30), (u32)g_rtl_rx_phys); /* RBSTART */
    outw((u16)(io + 0x3C), 0x0000);             /* IMR: polled */
    outw((u16)(io + 0x3E), 0xFFFF);             /* ISR: clear */
    outl((u16)(io + 0x44), 0x0000000Fu);        /* RCR: 8K, accept all, wrap */
    outl((u16)(io + 0x40), 0x03000700u);        /* TCR */
    outw((u16)(io + 0x38), 0xFFF0);             /* CAPR */
    outb((u16)(io + 0x37), 0x0C);               /* Cmd: RX_EN | TX_EN */
    outw((u16)(io + 0x3E), 0xFFFF);

    g_rtl_io = io;
    g_bus = bus;
    g_dev = dev;
    g_fn = fn;
    g_nic_kind = NIC_RTL8139;
    g_nic_name = "rtl8139";
    g_link_up = 1;
    g_nic_up = 1;
    kprintf("[ ok ] net: %s at %02x:%02x.%u, mac %02x:%02x:%02x:%02x:%02x:%02x, link %s\n",
            g_nic_name, g_bus, g_dev, g_fn, g_mac[0], g_mac[1], g_mac[2], g_mac[3],
            g_mac[4], g_mac[5], g_link_up ? "up" : "down");
    return 0;
}

void net_init(void)
{
    if (e1000_init() == 0)
        return;
    if (rtl8139_init() == 0)
        return;
    if (virtio_net_init() == 0)
        return;
    kprintf("[ ok ] net: no supported NIC found (networking disabled)\n");
}

/* ------------------------------------------------------------------ */
/* ARP                                                                 */
/* ------------------------------------------------------------------ */

struct arp_entry {
    u32 ip;
    u8 mac[6];
    int valid;
};

static struct arp_entry g_arp[8];
static u32 g_arp_next;

static void arp_cache_add(u32 ip, const u8 *mac)
{
    for (u32 i = 0; i < ARRAY_LEN(g_arp); i++) {
        if (g_arp[i].valid && g_arp[i].ip == ip) {
            memcpy(g_arp[i].mac, mac, 6);
            return;
        }
    }
    u32 slot = g_arp_next;
    for (u32 i = 0; i < ARRAY_LEN(g_arp); i++) {
        u32 idx = (g_arp_next + i) % ARRAY_LEN(g_arp);
        if (!g_arp[idx].valid) {
            slot = idx;
            break;
        }
    }
    g_arp_next = (slot + 1) % ARRAY_LEN(g_arp);
    g_arp[slot].ip = ip;
    memcpy(g_arp[slot].mac, mac, 6);
    g_arp[slot].valid = 1;
}

static int arp_lookup(u32 ip, u8 *mac)
{
    for (u32 i = 0; i < ARRAY_LEN(g_arp); i++) {
        if (g_arp[i].valid && g_arp[i].ip == ip) {
            memcpy(mac, g_arp[i].mac, 6);
            return 1;
        }
    }
    return 0;
}

static void arp_send_request(u32 ip)
{
    u8 frame[64];
    memset(frame, 0, sizeof(frame));
    memset(frame, 0xFF, 6);
    memcpy(frame + 6, g_mac, 6);
    wr16(frame + 12, 0x0806);
    u8 *a = frame + 14;
    wr16(a + 0, 1);
    wr16(a + 2, 0x0800);
    a[4] = 6;
    a[5] = 4;
    wr16(a + 6, 1);
    memcpy(a + 8, g_mac, 6);
    wr32(a + 14, g_ip);
    memset(a + 18, 0, 6);
    wr32(a + 24, ip);
    nic_tx_frame(frame, 42);
}

static void arp_send_reply(u32 to_ip, const u8 *to_mac)
{
    u8 frame[64];
    memset(frame, 0, sizeof(frame));
    memcpy(frame, to_mac, 6);
    memcpy(frame + 6, g_mac, 6);
    wr16(frame + 12, 0x0806);
    u8 *a = frame + 14;
    wr16(a + 0, 1);
    wr16(a + 2, 0x0800);
    a[4] = 6;
    a[5] = 4;
    wr16(a + 6, 2);
    memcpy(a + 8, g_mac, 6);
    wr32(a + 14, g_ip);
    memcpy(a + 18, to_mac, 6);
    wr32(a + 24, to_ip);
    nic_tx_frame(frame, 42);
}

static void arp_input(const u8 *a, u16 len)
{
    if (len < 28)
        return;
    if (rd16(a + 0) != 1 || rd16(a + 2) != 0x0800)
        return;
    if (a[4] != 6 || a[5] != 4)
        return;
    u16 op = rd16(a + 6);
    u32 spa = rd32(a + 14);
    u32 tpa = rd32(a + 24);
    if (spa != 0)
        arp_cache_add(spa, a + 8);
    if (op == 1 && g_ip != 0 && tpa == g_ip)
        arp_send_reply(spa, a + 8);
}

static int arp_resolve(u32 ip, u8 *mac, u32 timeout_ms)
{
    if (arp_lookup(ip, mac))
        return 0;
    u64 deadline = pit_uptime_ms() + timeout_ms;
    u64 next_send = 0;
    for (;;) {
        network_pump();
        if (arp_lookup(ip, mac))
            return 0;
        u64 now = pit_uptime_ms();
        if (now >= deadline)
            return -1;
        if (now >= next_send) {
            arp_send_request(ip);
            next_send = now + 100;
        }
        __asm__ volatile("pause");
    }
}

/* ------------------------------------------------------------------ */
/* DHCP client                                                         */
/* ------------------------------------------------------------------ */

struct dhcp_state {
    int valid;
    u8 type;
    u32 yiaddr;
    u32 mask;
    u32 gw;
    u32 dns;
    u32 server;
};

static struct dhcp_state g_dhcp;
static u32 g_dhcp_xid = 0x51494d47u;

static u32 ip_checksum_pseudo(u32 src, u32 dst, u8 proto,
                              const u8 *seg, u16 slen)
{
    u8 pseudo[12];
    wr32(pseudo + 0, src);
    wr32(pseudo + 4, dst);
    pseudo[8] = 0;
    pseudo[9] = proto;
    wr16(pseudo + 10, slen);
    u32 sum = sum16_add(0, pseudo, 12);
    sum = sum16_add(sum, seg, slen);
    u16 ck = sum16_finish(sum);
    if (ck == 0)
        ck = 0xFFFF;
    return ck;
}

static int ip_send(u32 src, u32 dst, u8 proto, const u8 *payload, u16 plen,
                   const u8 *dst_mac)
{
    static u8 frame[NET_FRAME_MAX];
    static u16 ip_id = 1;
    if ((u32)plen + 34 > sizeof(frame))
        return -1;
    memcpy(frame, dst_mac, 6);
    memcpy(frame + 6, g_mac, 6);
    wr16(frame + 12, 0x0800);
    u8 *ip = frame + 14;
    memset(ip, 0, 20);
    ip[0] = 0x45;
    ip[1] = 0;
    wr16(ip + 2, (u16)(20 + plen));
    wr16(ip + 4, ip_id++);
    wr16(ip + 6, 0);
    ip[8] = 64;
    ip[9] = proto;
    wr16(ip + 10, 0);
    wr32(ip + 12, src);
    wr32(ip + 16, dst);
    wr16(ip + 10, csum16(ip, 20));
    memcpy(ip + 20, payload, plen);
    return nic_tx_frame(frame, (u16)(14 + 20 + plen));
}

static void dhcp_input(const u8 *d, u16 len)
{
    if (len < 240)
        return;
    if (d[0] != 2)
        return;
    if (rd32(d + 4) != g_dhcp_xid)
        return;
    if (memcmp(d + 236, "\x63\x82\x53\x63", 4) != 0)
        return;
    struct dhcp_state st;
    memset(&st, 0, sizeof(st));
    st.valid = 1;
    st.yiaddr = rd32(d + 16);
    u16 pos = 240;
    while (pos < len) {
        u8 code = d[pos++];
        if (code == 0)
            continue;
        if (code == 255)
            break;
        if (pos >= len)
            break;
        u8 olen = d[pos++];
        if ((u32)pos + olen > len)
            break;
        const u8 *opt = d + pos;
        switch (code) {
        case 53:
            if (olen >= 1)
                st.type = opt[0];
            break;
        case 1:
            if (olen >= 4)
                st.mask = rd32(opt);
            break;
        case 3:
            if (olen >= 4)
                st.gw = rd32(opt);
            break;
        case 6:
            if (olen >= 4)
                st.dns = rd32(opt);
            break;
        case 54:
            if (olen >= 4)
                st.server = rd32(opt);
            break;
        default:
            break;
        }
        pos = (u16)(pos + olen);
    }
    g_dhcp = st;
}

static void dhcp_send(u8 msgtype, u32 req_ip, u32 server)
{
    static u8 udp[600];
    static u8 msg[600];
    memset(msg, 0, 300);
    msg[0] = 1; /* BOOTREQUEST */
    msg[1] = 1; /* Ethernet */
    msg[2] = 6; /* MAC length */
    msg[3] = 0;
    wr32(msg + 4, g_dhcp_xid);
    wr16(msg + 8, 0);
    wr16(msg + 10, 0x8000); /* broadcast flag */
    memcpy(msg + 28, g_mac, 6);
    msg[236] = 0x63;
    msg[237] = 0x82;
    msg[238] = 0x53;
    msg[239] = 0x63;
    u16 o = 240;
    msg[o++] = 53;
    msg[o++] = 1;
    msg[o++] = msgtype;
    msg[o++] = 55;
    msg[o++] = 3;
    msg[o++] = 1;
    msg[o++] = 3;
    msg[o++] = 6;
    if (req_ip) {
        msg[o++] = 50;
        msg[o++] = 4;
        wr32(msg + o, req_ip);
        o = (u16)(o + 4);
    }
    if (server) {
        msg[o++] = 54;
        msg[o++] = 3;
        wr32(msg + o, server);
        o = (u16)(o + 3);
    }
    msg[o++] = 255;

    u16 total = (u16)(o + 8);
    wr16(udp + 0, 68);
    wr16(udp + 2, 67);
    wr16(udp + 4, total);
    wr16(udp + 6, 0);
    memcpy(udp + 8, msg, o);
    wr16(udp + 6, (u16)ip_checksum_pseudo(0, 0xFFFFFFFFu, 17, udp, total));
    u8 bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    ip_send(0, 0xFFFFFFFFu, 17, udp, total, bcast);
}

static int dhcp_wait(u8 want, u32 timeout_ms)
{
    u64 deadline = pit_uptime_ms() + timeout_ms;
    for (;;) {
        network_pump();
        if (g_dhcp.valid && (g_dhcp.type == want || g_dhcp.type == 6))
            return g_dhcp.type == want;
        if (pit_uptime_ms() >= deadline)
            return 0;
        __asm__ volatile("pause");
    }
}

void net_dhcp(void)
{
    if (!g_nic_up) {
        kprintf("net: dhcp: no network device\n");
        return;
    }
    g_ip = 0;
    g_mask = 0;
    g_gw = 0;
    g_dns = 0;
    g_dhcp_xid++;
    int offered = 0;
    for (int attempt = 0; attempt < 3 && !offered; attempt++) {
        g_dhcp.valid = 0;
        dhcp_send(1, 0, 0);
        offered = dhcp_wait(2, 400);
    }
    if (!offered) {
        kprintf("net: dhcp: no offer received\n");
        return;
    }
    u32 yiaddr = g_dhcp.yiaddr;
    u32 server = g_dhcp.server;
    for (int attempt = 0; attempt < 3; attempt++) {
        g_dhcp.valid = 0;
        dhcp_send(3, yiaddr, server);
        if (dhcp_wait(5, 400)) {
            g_ip = g_dhcp.yiaddr;
            g_mask = g_dhcp.mask;
            g_gw = g_dhcp.gw;
            g_dns = g_dhcp.dns;
            char ip_s[16], mask_s[16], gw_s[16], dns_s[16];
            ip_to_str(g_ip, ip_s);
            ip_to_str(g_mask, mask_s);
            ip_to_str(g_gw, gw_s);
            ip_to_str(g_dns, dns_s);
            kprintf("net: dhcp: ip %s netmask %s gateway %s dns %s\n", ip_s, mask_s,
                    gw_s, dns_s);
            return;
        }
        if (g_dhcp.valid && g_dhcp.type == 6)
            break;
    }
    kprintf("net: dhcp: no acknowledgement\n");
}

/* ------------------------------------------------------------------ */
/* IPv4 / ICMP                                                         */
/* ------------------------------------------------------------------ */

static int g_ping_seq;
static int g_ping_reply;
static u8 g_ping_ttl;
static u32 g_ping_src;

static void icmp_input(u32 src, const u8 *icmp, u16 len, u8 ttl)
{
    if (len < 8)
        return;
    if (icmp[0] != 0) /* echo reply */
        return;
    u16 id = rd16(icmp + 4);
    u16 seq = rd16(icmp + 6);
    if (id != 0x5149 || (int)seq != g_ping_seq)
        return;
    g_ping_reply = 1;
    g_ping_src = src;
    g_ping_ttl = ttl;
}

static void udp_input(u32 src, u32 dst, const u8 *udp, u16 len)
{
    (void)dst;
    if (len < 8)
        return;
    u16 sport = rd16(udp + 0);
    u16 dport = rd16(udp + 2);
    u16 ulen = rd16(udp + 4);
    if (ulen < 8)
        return;
    if (ulen > len)
        ulen = len;
    if (dport == 68 && ulen > 8) {
        dhcp_input(udp + 8, (u16)(ulen - 8));
        return;
    }
    if (dns_udp_input(sport, dport, udp + 8, (u16)(ulen - 8)))
        return;
    sock_udp_input(src, sport, dport, udp + 8, (u16)(ulen - 8));
}

static void ip_input(const u8 *ip, u16 len)
{
    if (len < 20)
        return;
    if ((ip[0] >> 4) != 4)
        return;
    u32 ihl = (u32)(ip[0] & 0x0F) * 4;
    if (ihl < 20 || len < ihl)
        return;
    u16 total = rd16(ip + 2);
    if (total < ihl || total > len)
        return;
    u8 proto = ip[9];
    u32 src = rd32(ip + 12);
    u32 dst = rd32(ip + 16);
    const u8 *pl = ip + ihl;
    u16 plen = (u16)(total - ihl);
    if (proto == 1) {
        icmp_input(src, pl, plen, ip[8]);
    } else if (proto == 17) {
        if (g_ip == 0 || dst == g_ip || dst == 0xFFFFFFFFu || dst == (g_ip | ~g_mask))
            udp_input(src, dst, pl, plen);
    } else if (proto == 6) {
        if (g_ip != 0 && dst == g_ip && plen >= 20) {
            u32 ihl4 = (u32)(pl[12] >> 4) * 4;
            if (ihl4 >= 20 && ihl4 <= plen) {
                u16 sport = rd16(pl + 0);
                u16 dport = rd16(pl + 2);
                u32 seq = rd32(pl + 4);
                u32 ack = rd32(pl + 8);
                u8 flags = pl[13];
                u16 window = rd16(pl + 14);
                sock_tcp_input(src, sport, dport, seq, ack, flags,
                               window, pl + ihl4, (u16)(plen - ihl4));
            }
        }
    }
}

static void network_pump(void)
{
    /* A local buffer (not static): the IPv4 path may reply from
     * inside ip_input(), which used to clobber a shared frame. */
    u8 frame[NET_FRAME_MAX];
    u16 len;
    while (nic_rx_frame(frame, &len)) {
        if (len < 14)
            continue;
        u16 type = rd16(frame + 12);
        if (type == 0x0806) {
            arp_input(frame + 14, (u16)(len - 14));
        } else if (type == 0x0800) {
            if (len >= 14 + 20)
                arp_cache_add(rd32(frame + 14 + 12), frame + 6);
            ip_input(frame + 14, (u16)(len - 14));
        }
    }
}

static int parse_ip(const char *s, u32 *out, const char **end)
{
    u32 ip = 0;
    u32 cur = 0;
    int parts = 0;
    int digits = 0;
    while ((*s >= '0' && *s <= '9') || *s == '.') {
        if (*s == '.') {
            if (!digits || ++parts > 3)
                return -1;
            ip = (ip << 8) | cur;
            cur = 0;
            digits = 0;
        } else {
            cur = cur * 10 + (u32)(*s - '0');
            if (cur > 255)
                return -1;
            digits++;
        }
        s++;
    }
    if (parts != 3 || !digits)
        return -1;
    ip = (ip << 8) | cur;
    *out = ip;
    if (end)
        *end = s;
    return 0;
}

void net_ping_cmd(const char *arg)
{
    if (!g_nic_up) {
        kprintf("ping: no network device\n");
        return;
    }
    u32 dst;
    const char *end = arg;
    if (parse_ip(arg, &dst, &end) != 0) {
        kprintf("ping: usage: ping IP [COUNT]\n");
        return;
    }
    if (g_ip == 0) {
        kprintf("ping: no IP address configured (run dhcp first)\n");
        return;
    }
    int count = 1;
    while (*end == ' ' || *end == '\t')
        end++;
    if (*end >= '0' && *end <= '9') {
        count = 0;
        while (*end >= '0' && *end <= '9') {
            count = count * 10 + (*end - '0');
            end++;
        }
    }
    if (count < 1)
        count = 1;
    if (count > 5)
        count = 5;

    u8 mac[6];
    if (arp_resolve(net_next_hop(dst), mac, 500) != 0) {
        char dst_s[16];
        ip_to_str(dst, dst_s);
        kprintf("ping: %s: no ARP reply\n", dst_s);
        return;
    }

    int sent = 0;
    int got = 0;
    for (int seq = 1; seq <= count; seq++) {
        u8 icmp[64];
        memset(icmp, 0, sizeof(icmp));
        icmp[0] = 8; /* echo request */
        icmp[1] = 0;
        wr16(icmp + 4, 0x5149);
        wr16(icmp + 6, (u16)seq);
        for (int i = 0; i < 56; i++)
            icmp[8 + i] = (u8)(i & 0xFF);
        wr16(icmp + 2, csum16(icmp, 64));
        g_ping_seq = seq;
        g_ping_reply = 0;
        u64 t0 = pit_uptime_ms();
        ip_send(g_ip, dst, 1, icmp, 64, mac);
        sent++;
        u64 deadline = pit_uptime_ms() + 500;
        while (!g_ping_reply && pit_uptime_ms() < deadline) {
            network_pump();
            __asm__ volatile("pause");
        }
        char dst_s[16];
        ip_to_str(dst, dst_s);
        if (g_ping_reply) {
            got++;
            u32 dt = (u32)(pit_uptime_ms() - t0);
            char src_s[16];
            ip_to_str(g_ping_src, src_s);
            kprintf("ping: reply from %s: seq %d bytes=56 ttl=%u time %u ms\n", src_s,
                    seq, g_ping_ttl, dt);
        } else {
            kprintf("ping: %s: seq %d timeout\n", dst_s, seq);
        }
    }
    int loss = sent > 0 ? (sent - got) * 100 / sent : 100;
    kprintf("ping: %d sent, %d received, %d%% loss\n", sent, got, loss);
}

void net_status(void)
{
    if (!g_nic_up) {
        kprintf("net: no network device\n");
        return;
    }
    kprintf("net: %s at %02x:%02x.%u, mac %02x:%02x:%02x:%02x:%02x:%02x, link %s\n",
            g_nic_name, g_bus, g_dev, g_fn, g_mac[0], g_mac[1], g_mac[2], g_mac[3],
            g_mac[4], g_mac[5], g_link_up ? "up" : "down");
    if (g_ip == 0) {
        kprintf("net: ip not configured (run dhcp)\n");
    } else {
        char ip_s[16], mask_s[16], gw_s[16], dns_s[16];
        ip_to_str(g_ip, ip_s);
        ip_to_str(g_mask, mask_s);
        ip_to_str(g_gw, gw_s);
        ip_to_str(g_dns, dns_s);
        kprintf("net: ip %s netmask %s gateway %s dns %s\n", ip_s, mask_s, gw_s,
                dns_s);
    }
    kprintf("net: rx %u tx %u packets\n", g_rx_packets, g_tx_packets);
}

/* ------------------------------------------------------------------ */
/* Network API for the socket layer (kernel/sock.c)                    */
/* ------------------------------------------------------------------ */

int net_ready(void)
{
    return g_nic_up;
}

u32 net_my_ip(void)
{
    return g_ip;
}

u32 net_dns_server(void)
{
    return g_dns;
}

/* Next hop for a destination: the destination itself when it is on our
 * subnet (or a broadcast), otherwise the default gateway. */
u32 net_next_hop(u32 dst_ip)
{
    if (g_ip == 0)
        return 0;
    if (dst_ip == 0xFFFFFFFFu)
        return dst_ip;
    if ((dst_ip & g_mask) == (g_ip & g_mask))
        return dst_ip;
    return g_gw;
}

void net_poll(void)
{
    if (g_nic_up)
        network_pump();
}

int net_arp_resolve(u32 ip, u8 *mac, u32 timeout_ms)
{
    if (!g_nic_up)
        return -1;
    return arp_resolve(ip, mac, timeout_ms);
}

int net_arp_lookup(u32 ip, u8 *mac)
{
    return arp_lookup(ip, mac);
}

int net_udp_send(u32 dst_ip, u16 sport, u16 dport, const u8 *data, u16 len)
{
    static u8 udp[1500];
    u8 mac[6];

    if (!g_nic_up || g_ip == 0)
        return -1;
    if ((u32)len + 8 > sizeof(udp))
        return -1;
    u32 hop = net_next_hop(dst_ip);
    if (!hop || !arp_lookup(hop, mac))
        return -1;
    wr16(udp + 0, sport);
    wr16(udp + 2, dport);
    wr16(udp + 4, (u16)(len + 8));
    wr16(udp + 6, 0);
    if (len > 0)
        memcpy(udp + 8, data, len);
    wr16(udp + 6, ip_checksum_pseudo(g_ip, dst_ip, 17, udp, (u16)(len + 8)));
    return ip_send(g_ip, dst_ip, 17, udp, (u16)(len + 8), mac);
}

int net_tcp_send(u32 dst_ip, u16 sport, u16 dport, u32 seq, u32 ack, u8 flags,
                 u16 window, const u8 *data, u16 len)
{
    static u8 seg[1500];
    u8 mac[6];

    if (!g_nic_up || g_ip == 0)
        return -1;
    if ((u32)len + 20 > sizeof(seg))
        return -1;
    u32 hop = net_next_hop(dst_ip);
    if (!hop || !arp_lookup(hop, mac))
        return -1;
    memset(seg, 0, 20);
    wr16(seg + 0, sport);
    wr16(seg + 2, dport);
    wr32(seg + 4, seq);
    wr32(seg + 8, ack);
    seg[12] = 0x50;
    seg[13] = flags;
    wr16(seg + 14, window);
    wr16(seg + 16, 0);
    wr16(seg + 18, 0);
    if (len > 0)
        memcpy(seg + 20, data, len);
    wr16(seg + 16, ip_checksum_pseudo(g_ip, dst_ip, 6, seg, (u16)(20 + len)));
    return ip_send(g_ip, dst_ip, 6, seg, (u16)(20 + len), mac);
}
