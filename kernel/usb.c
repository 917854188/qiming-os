/* SPDX-License-Identifier: GPL-2.0-only */
#include "usb.h"
#include "pci.h"
#include "io.h"
#include "pmm.h"
#include "layout.h"
#include "pit.h"
#include "input.h"
#include "printf.h"
#include "string.h"
#include "bt.h"

/*
 * Intel PIIX3 UHCI (8086:7020) host controller, USB enumeration and a HID
 * boot keyboard.  The controller is polled: a frame list points at a
 * control queue head chained to a periodic interrupt queue head.  Control
 * transfers wait for their transfer descriptors to complete; completed HID
 * interrupt reports are collected from the timer tick (usb_poll).
 */

#define UHCI_VENDOR 0x8086
#define UHCI_DEVICE 0x7020
#define UHCI_IO_BAR 0x20

#define UHCI_CMD     0x00
#define UHCI_STS     0x02
#define UHCI_INTR    0x04
#define UHCI_FRNUM   0x06
#define UHCI_FLBASE  0x08
#define UHCI_SOFMOD  0x0C
#define UHCI_PORT1   0x10
#define UHCI_PORT2   0x12

#define UHCI_CMD_RS       0x0001
#define UHCI_CMD_HCRESET  0x0002
#define UHCI_CMD_GRESET   0x0004
#define UHCI_CMD_CF       0x0040
#define UHCI_CMD_MAXP64   0x0080
#define UHCI_STS_HCHALTED 0x0020
#define UHCI_STS_BITS     0x003F

#define PORT_CCS   0x0001
#define PORT_CSC   0x0002
#define PORT_PES   0x0004
#define PORT_PEC   0x0008
#define PORT_PR    0x0200
#define PORT_LS    0x0100

#define TD_PID_IN    0x69
#define TD_PID_OUT   0xE1
#define TD_PID_SETUP 0x2D

#define TD_ACTIVE   0x00800000u
#define TD_IOC      0x01000000u
#define TD_LS       0x04000000u
#define TD_ERR_SHIFT 27
#define TD_STALLED  0x00400000u
#define TD_DBERR    0x00200000u
#define TD_BABBLE   0x00100000u
#define TD_NAK      0x00080000u
#define TD_CRC      0x00040000u
#define TD_BITSTUFF 0x00020000u
#define TD_ERR      0x00760000u

#define QH_TYPE     0x00000002u
#define QH_TERM     0x00000001u
#define TD_DEPTH    0x00000004u

#define USB_MAX_DEVS 8
#define USB_MAX_ADDR 8
#define USB_CTRL_MAX 256

/* One page holds two queue heads, 48 transfer descriptors and buffers. */
#define USB_DATA_QH_CTRL 0
#define USB_DATA_QH_INT  16
#define USB_DATA_TD0     32
#define USB_TD_COUNT     48
#define USB_TD_POLL      (USB_TD_COUNT - 1)
#define USB_DATA_BUF     (USB_DATA_TD0 + USB_TD_COUNT * 32) /* 1568 */
#define USB_BUF_SIZE     512
#define USB_DATA_HID     (USB_DATA_BUF + USB_BUF_SIZE)      /* 2080 */
#define USB_DATA_BT_EVT  (USB_DATA_HID + 8)                 /* 2088 */
#define USB_DATA_BT_IN   (USB_DATA_BT_EVT + 32)             /* 2120 */
#define USB_DATA_BT_OUT  (USB_DATA_BT_IN + 512)             /* 2632 */
#define USB_BT_EVT_MAX   32
#define USB_BT_BULK_MAX  512

struct uhci_qh {
    volatile u32 horiz;
    volatile u32 vert;
} __attribute__((packed));

struct uhci_td {
    volatile u32 link;
    volatile u32 status;
    volatile u32 token;
    volatile u32 buffer;
    u32 sw[4];
} __attribute__((packed));

struct usb_device {
    int used;
    int port;
    int is_hub;
    int hub_ports;
    char loc[16];
    int addr;
    int low_speed;
    u16 vendor;
    u16 product;
    u8 dev_class;
    u8 dev_subclass;
    u8 dev_proto;
    u8 if_class;
    u8 if_subclass;
    u8 if_protocol;
    u8 ep_in;
    u8 ep_out;
    u16 ep_in_max;
    u8 ep_in_interval;
    u16 ep_out_max;
    u8 ep_out_interval;
    u8 if_num;
    int ep0_max;
    u8 ep_evt;
    u16 ep_evt_max;
    u8 ep_bulk_in;
    u16 ep_bulk_in_max;
    u8 ep_bulk_out;
    u16 ep_bulk_out_max;
    char product_name[48];
};

static u8 g_bus, g_dev, g_fn;
static u16 g_io;
static volatile u32 *g_frames;
static u8 *g_data;
static int g_ready;
static int g_ports;
static struct usb_device g_devs[USB_MAX_DEVS];
static int g_dev_count;
static int g_next_addr = 1;
static int g_kbd_dev = -1;
static int g_kbd_toggle;
static u8 g_prev_keys[6];
static int g_bt_dev = -1;
static int g_bt_evt_toggle;
static int g_bt_in_toggle;
static int g_bt_out_toggle;
static void usb_bt_attach(struct usb_device *d, int idx);

static struct uhci_qh *qh_ctrl(void)
{
    return (struct uhci_qh *)(g_data + USB_DATA_QH_CTRL);
}

static struct uhci_qh *qh_int(void)
{
    return (struct uhci_qh *)(g_data + USB_DATA_QH_INT);
}

static struct uhci_td *td_at(int i)
{
    return (struct uhci_td *)(g_data + USB_DATA_TD0 + i * 32);
}

static u8 *usb_buf(void)
{
    return g_data + USB_DATA_BUF;
}

static u8 *usb_hid_buf(void)
{
    return g_data + USB_DATA_HID;
}

static u32 dma_phys(const void *p)
{
    return (u32)virt_to_phys((u64)p);
}

static void usb_delay_ms(u32 ms)
{
    u64 deadline = pit_uptime_ms() + ms;
    while (pit_uptime_ms() < deadline)
        __asm__ volatile("pause");
}

static void td_prepare(struct uhci_td *td, u32 link, u8 pid, u8 addr, u8 ep,
                       int toggle, int low_speed, u32 buf_phys, u16 len, int ioc)
{
    u32 maxlen = len ? (u32)(len - 1) : 0x7FFu;
    td->link = link;
    td->token = (maxlen << 21) | ((u32)(toggle ? 1 : 0) << 19) |
                ((u32)(ep & 0x0F) << 15) | ((u32)(addr & 0x7F) << 8) | pid;
    td->buffer = buf_phys;
    td->status = ((u32)3 << TD_ERR_SHIFT) | (low_speed ? TD_LS : 0) |
                 (ioc ? TD_IOC : 0) | TD_ACTIVE | 0x7FFu;
    __asm__ volatile("" ::: "memory");
}

/*
 * Control transfer on endpoint 0.  Returns the number of bytes received for
 * IN transfers (0 for OUT/no-data) or -1 on error.  Data stage chunks are at
 * most ep0_max bytes and buffers always live in the DMA page.
 */
static int usb_control(int addr, int ep0_max, int low_speed, u8 bm,
                       u8 req, u16 wv, u16 wi, u8 *data, u16 len, int dir_in)
{
    if (!g_ready || len > USB_CTRL_MAX || ep0_max < 8 || ep0_max > 64)
        return -1;

    struct uhci_qh *qc = qh_ctrl();
    u8 *setup = usb_buf();
    u8 *stage = setup + 8;

    for (int attempt = 0; attempt < 3; attempt++) {
        setup[0] = bm;
        setup[1] = req;
        setup[2] = (u8)(wv & 0xFF);
        setup[3] = (u8)(wv >> 8);
        setup[4] = (u8)(wi & 0xFF);
        setup[5] = (u8)(wi >> 8);
        setup[6] = (u8)(len & 0xFF);
        setup[7] = (u8)(len >> 8);
        if (len > 0 && !dir_in)
            memcpy(stage, data, len);

        int ntd = 0;
        int setup_td = ntd;
        td_prepare(td_at(ntd++), 0, TD_PID_SETUP, (u8)addr, 0, 0, low_speed,
                   dma_phys(setup), 8, 0);
        int first_data_td = -1, data_tds = 0;
        if (len > 0) {
            first_data_td = ntd;
            int off = 0;
            int toggle = 1;
            while (off < len) {
                int chunk = len - off;
                if (chunk > ep0_max)
                    chunk = ep0_max;
                td_prepare(td_at(ntd++), 0, dir_in ? TD_PID_IN : TD_PID_OUT,
                           (u8)addr, 0, toggle, low_speed,
                           dma_phys(stage + off), (u16)chunk, 0);
                data_tds++;
                off += chunk;
                toggle ^= 1;
            }
        }
        int status_pid = (len > 0 && dir_in) ? TD_PID_OUT : TD_PID_IN;
        td_prepare(td_at(ntd++), QH_TERM, (u8)status_pid, (u8)addr, 0, 1,
                   low_speed, dma_phys(stage), 0, 0);

        (void)setup_td;
        for (int i = 0; i < ntd - 1; i++)
            td_at(i)->link = dma_phys(td_at(i + 1)) | TD_DEPTH;
        td_at(ntd - 1)->link = QH_TERM;
        __asm__ volatile("" ::: "memory");

        qc->vert = dma_phys(td_at(0));
        __asm__ volatile("" ::: "memory");

        u64 deadline = pit_uptime_ms() + 250;
        int bad = 0;
        for (;;) {
            int active = 0;
            bad = 0;
            for (int i = 0; i < ntd; i++) {
                u32 st = td_at(i)->status;
                if (st & TD_ACTIVE)
                    active++;
                else if (st & (TD_ERR | TD_NAK))
                    bad = 1;
            }
            if (bad || !active)
                break;
            if (pit_uptime_ms() >= deadline) {
                bad = 1;
                break;
            }
            __asm__ volatile("pause");
        }
        qc->vert = QH_TERM;
        __asm__ volatile("" ::: "memory");

        if (!bad) {
            int got = 0;
            if (len > 0 && dir_in && data_tds > 0) {
                int off = 0;
                for (int i = 0; i < data_tds; i++) {
                    int chunk = len - off;
                    if (chunk > ep0_max)
                        chunk = ep0_max;
                    u32 st = td_at(first_data_td + i)->status;
                    int n = (int)((st & 0x7FFu) + 1u) & 0x7FF;
                    if (n > chunk)
                        n = chunk;
                    got += n;
                    off += chunk;
                }
                if (got > len)
                    got = len;
                memcpy(data, stage, got);
            }
            return dir_in ? got : 0;
        }
        usb_delay_ms(3);
    }
    return -1;
}

/* Bulk transfer over the control queue head: the buffer is split into
 * max-packet TDs chained breadth-first, each with its own data toggle.  The
 * transfer is polled (no dependency on timer interrupts, so it also works
 * while interrupts are masked around a block-layer operation) and retried
 * while the device answers NAK.  Returns the number of bytes transferred
 * (IN: received, OUT: len) or -1. */
int usb_bulk_transfer(const struct usb_bulk_endpoint *ep, int in, u8 *buf,
                      u16 len, int *toggle)
{
    if (!g_ready || !ep || !buf || !toggle || len == 0)
        return -1;
    if (len > 512)
        return -1;
    u16 mps = in ? ep->ep_in_max : ep->ep_out_max;
    if (mps == 0 || mps > 64)
        mps = 64;
    int nt = (int)((len + mps - 1) / mps);
    if (nt <= 0 || nt > 8)
        return -1;
    u8 epnum = in ? ep->ep_in : ep->ep_out;
    if (!(epnum & 0x0F))
        return -1;
    struct uhci_qh *qc = qh_ctrl();
    for (int attempt = 0; attempt < 400; attempt++) {
        int off = 0;
        for (int i = 0; i < nt; i++) {
            u16 chunk = (u16)(len - off > mps ? mps : len - off);
            u32 link = (i == nt - 1) ? QH_TERM
                                     : (dma_phys(td_at(i + 1)) | TD_DEPTH);
            td_prepare(td_at(i), link, in ? TD_PID_IN : TD_PID_OUT,
                       (u8)(ep->addr & 0x7F), (u8)(epnum & 0x0F),
                       (*toggle ^ (i & 1)) != 0, ep->low_speed,
                       dma_phys(buf + off), chunk, i == nt - 1 ? 1 : 0);
            off += chunk;
        }
        __asm__ volatile("" ::: "memory");
        qc->vert = dma_phys(td_at(0));
        __asm__ volatile("" ::: "memory");
        int err = 0, nak = 0, shortpkt = 0;
        u32 got = 0;
        for (u32 spins = 0; spins < 2000000u; spins++) {
            err = 0;
            nak = 0;
            shortpkt = 0;
            got = 0;
            int active = 0;
            for (int i = 0; i < nt; i++) {
                u32 st = td_at(i)->status;
                if (st & TD_NAK) {
                    nak = 1;
                    break;
                }
                if (st & TD_ACTIVE) {
                    active = 1;
                    continue;
                }
                if (st & TD_ERR) {
                    err = 1;
                    break;
                }
                u16 want = (u16)(len - (u16)(i * mps) > mps
                                     ? mps
                                     : len - (u16)(i * mps));
                u32 n = (st & 0x7FFu) + 1u;
                if (n > want)
                    n = want;
                got += n;
                if (n < want)
                    shortpkt = 1;
            }
            if (err || nak || !active || shortpkt)
                break;
            __asm__ volatile("pause");
        }
        qc->vert = QH_TERM;
        __asm__ volatile("" ::: "memory");
        if (err)
            return -1;
        if (nak) {
            for (volatile u32 z = 0; z < 2000u; z++)
                __asm__ volatile("pause");
            continue;
        }
        u32 completed = (got + mps - 1) / mps;
        *toggle ^= (int)(completed & 1u);
        return in ? (int)got : (int)len;
    }
    return -1;
}

static u8 *usb_bt_evt_buf(void)
{
    return g_data + USB_DATA_BT_EVT;
}

static u8 *usb_bt_in_buf(void)
{
    return g_data + USB_DATA_BT_IN;
}

static u8 *usb_bt_out_buf(void)
{
    return g_data + USB_DATA_BT_OUT;
}

/* Single bulk/interrupt transfer on the control queue head.  Returns the
 * number of bytes received for IN, 0 for OUT, or -1 on a bus error/timeout. */
static int usb_bt_xfer(int in, u8 ep, u8 *buf, u16 len, int *toggle)
{
    if (g_bt_dev < 0 || !g_ready)
        return -1;
    struct usb_device *d = &g_devs[g_bt_dev];
    struct uhci_qh *qc = qh_ctrl();
    struct uhci_td *td = td_at(0);
    td_prepare(td, QH_TERM, in ? TD_PID_IN : TD_PID_OUT, (u8)d->addr,
               (u8)(ep & 0x0F), *toggle, d->low_speed, dma_phys(buf), len, 1);
    __asm__ volatile("" ::: "memory");
    qc->vert = dma_phys(td);
    __asm__ volatile("" ::: "memory");
    u64 deadline = pit_uptime_ms() + 40;
    int got = 0;
    int err = 0;
    for (;;) {
        u32 st = td->status;
        if (!(st & TD_ACTIVE)) {
            if (st & TD_NAK) {
                got = 0;
            } else if (st & TD_ERR) {
                err = 1;
            } else {
                got = (int)((st & 0x7FFu) + 1u) & 0x7FF;
                if (got > (int)len)
                    got = (int)len;
                if (got > 0)
                    *toggle ^= 1;
            }
            break;
        }
        if (pit_uptime_ms() >= deadline) {
            err = 1;
            break;
        }
        __asm__ volatile("pause");
    }
    qc->vert = QH_TERM;
    __asm__ volatile("" ::: "memory");
    if (err)
        return -1;
    return in ? got : 0;
}

/* USB HCI transport: commands over the control endpoint, ACL data over the
 * bulk endpoints and events over the interrupt IN endpoint. */
static int usb_bt_send(const u8 *pkt, u16 len)
{
    if (g_bt_dev < 0 || !g_ready || len < 2)
        return -1;
    struct usb_device *d = &g_devs[g_bt_dev];
    if (pkt[0] == 0x01) {
        if ((u16)(len - 1) > 256)
            return -1;
        u8 *out = usb_bt_out_buf();
        memcpy(out, pkt + 1, (size_t)(len - 1));
        int r = usb_control(d->addr, d->ep0_max, d->low_speed, 0x20, 0x00,
                            0, (u16)d->if_num, out, (u16)(len - 1), 0);
        return r < 0 ? -1 : 0;
    }
    if (pkt[0] == 0x02) {
        if ((u16)(len - 1) > USB_BT_BULK_MAX)
            return -1;
        u8 *out = usb_bt_out_buf();
        memcpy(out, pkt + 1, (size_t)(len - 1));
        return usb_bt_xfer(0, d->ep_bulk_out, out, (u16)(len - 1),
                           &g_bt_out_toggle) < 0 ? -1 : 0;
    }
    return -1;
}

static int usb_bt_pump(void)
{
    if (g_bt_dev < 0 || !g_ready)
        return -1;
    struct usb_device *d = &g_devs[g_bt_dev];
    u8 pkt[USB_BT_BULK_MAX + 1];
    if (d->ep_evt) {
        u8 *buf = usb_bt_evt_buf();
        u16 elen = d->ep_evt_max ? d->ep_evt_max : 16;
        if (elen > USB_BT_EVT_MAX)
            elen = USB_BT_EVT_MAX;
        int n = usb_bt_xfer(1, d->ep_evt, buf, elen, &g_bt_evt_toggle);
        if (n >= 2) {
            pkt[0] = 0x04;
            memcpy(pkt + 1, buf, (size_t)n);
            bt_rx_hci(pkt, (u16)(n + 1));
        }
    }
    if (d->ep_bulk_in) {
        u8 *buf = usb_bt_in_buf();
        int n = usb_bt_xfer(1, d->ep_bulk_in, buf, USB_BT_BULK_MAX,
                            &g_bt_in_toggle);
        if (n >= 2) {
            pkt[0] = 0x02;
            memcpy(pkt + 1, buf, (size_t)n);
            bt_rx_hci(pkt, (u16)(n + 1));
        }
    }
    return 0;
}

static const struct bt_transport g_bt_transport = {
    "USB HCI",
    usb_bt_send,
    usb_bt_pump,
};

static void usb_bt_attach(struct usb_device *d, int idx)
{
    if (g_bt_dev >= 0)
        return;
    g_bt_dev = idx;
    g_bt_evt_toggle = 0;
    g_bt_in_toggle = 0;
    g_bt_out_toggle = 0;
    bt_register_transport(&g_bt_transport);
    kprintf("[ ok ] usb: Bluetooth HCI at addr %d (interface %u, evt 0x%02x, "
            "bulk 0x%02x/0x%02x)\n",
            d->addr, d->if_num, d->ep_evt, d->ep_bulk_in, d->ep_bulk_out);
}

static int usb_get_string(int addr, int ep0_max, int low_speed, u8 index,
                          char *out, size_t cap)
{
    u8 buf[USB_CTRL_MAX];
    if (index == 0)
        return -1;
    int n = usb_control(addr, ep0_max, low_speed, 0x80, 6,
                        (u16)(0x0300 | index), 0x0409, buf, 2, 1);
    if (n < 2 || buf[0] < 2 || buf[1] != 3)
        return -1;
    int dlen = buf[0];
    if (dlen > USB_CTRL_MAX)
        dlen = USB_CTRL_MAX;
    n = usb_control(addr, ep0_max, low_speed, 0x80, 6,
                    (u16)(0x0300 | index), 0x0409, buf, (u16)dlen, 1);
    if (n < 2)
        return -1;
    if (n > dlen)
        n = dlen;
    size_t k = 0;
    for (int i = 2; i + 1 < n && k + 1 < cap; i += 2) {
        u8 lo = buf[i];
        u8 hi = buf[i + 1];
        if (hi == 0 && lo >= 0x20 && lo < 0x7F)
            out[k++] = (char)lo;
        else
            out[k++] = '?';
    }
    out[k] = '\0';
    return (int)k;
}

static int usb_enumerate(const char *loc, int addr, int low_speed, int depth)
{
    u8 desc[USB_CTRL_MAX];
    u8 devdesc[USB_CTRL_MAX];
    char product[48];
    char manuf[32];

    int n = usb_control(0, 8, low_speed, 0x80, 6, 0x0100, 0, devdesc, 8, 1);
    if (n < 8)
        return -1;
    int ep0 = devdesc[7];
    if (low_speed)
        ep0 = 8;
    else if (ep0 != 8 && ep0 != 16 && ep0 != 32 && ep0 != 64)
        ep0 = 8;

    if (usb_control(0, ep0, low_speed, 0x00, 5, (u16)addr, 0, 0, 0, 0) < 0)
        return -1;
    usb_delay_ms(5);

    n = usb_control(addr, ep0, low_speed, 0x80, 6, 0x0100, 0, devdesc, 18, 1);
    if (n < 18 || devdesc[1] != 1)
        return -1;

    u16 vendor = (u16)(devdesc[8] | (devdesc[9] << 8));
    u16 prod = (u16)(devdesc[10] | (devdesc[11] << 8));
    u8 dev_class = devdesc[4];
    u8 dev_sub = devdesc[5];
    u8 dev_proto = devdesc[6];
    u8 i_manuf = devdesc[14];
    u8 i_prod = devdesc[15];

    n = usb_control(addr, ep0, low_speed, 0x80, 6, 0x0200, 0, desc, 9, 1);
    if (n < 9 || desc[1] != 2)
        return -1;
    int total = desc[2] | (desc[3] << 8);
    if (total < 9)
        return -1;
    if (total > USB_CTRL_MAX)
        total = USB_CTRL_MAX;
    n = usb_control(addr, ep0, low_speed, 0x80, 6, 0x0200, 0, desc, (u16)total, 1);
    if (n < 9)
        return -1;

    u8 if_class = 0, if_sub = 0, if_proto = 0;
    u8 ep_in = 0, ep_out = 0, ep_in_interval = 0, ep_out_interval = 0;
    u16 ep_in_max = 0, ep_out_max = 0;
    u8 if_num = 0;
    u8 ep_evt = 0, ep_bulk_in = 0, ep_bulk_out = 0;
    u16 ep_evt_max = 0, ep_bulk_in_max = 0, ep_bulk_out_max = 0;
    int have_if = 0;
    u8 cfg_value = 1;
    int off = 0;
    while (off + 2 <= n) {
        u8 dlen = desc[off];
        u8 dtype = desc[off + 1];
        if (dlen < 2 || off + dlen > n)
            break;
        if (dtype == 2 && dlen >= 9) {
            cfg_value = desc[off + 5];
        } else if (dtype == 4 && dlen >= 9) {
            if (!have_if) {
                have_if = 1;
                if_num = desc[off + 2];
                if_class = desc[off + 5];
                if_sub = desc[off + 6];
                if_proto = desc[off + 7];
            }
        } else if (dtype == 5 && dlen >= 7) {
            u8 ea = desc[off + 2];
            u8 attr = desc[off + 3];
            u16 mp = (u16)(desc[off + 4] | (desc[off + 5] << 8));
            if (mp & 0x7FF)
                mp &= 0x7FF;
            u8 etype = (u8)(attr & 3);
            if (ea & 0x80) {
                if (etype == 3 && ep_evt == 0) {
                    ep_evt = ea;
                    ep_evt_max = mp;
                } else if (etype == 2 && ep_bulk_in == 0) {
                    ep_bulk_in = ea;
                    ep_bulk_in_max = mp;
                }
                if ((attr & 3) == 3 || ep_in == 0) {
                    ep_in = ea;
                    ep_in_max = mp;
                    ep_in_interval = desc[off + 6];
                }
            } else {
                if (etype == 2 && ep_bulk_out == 0) {
                    ep_bulk_out = ea;
                    ep_bulk_out_max = mp;
                }
                if (ep_out == 0) {
                    ep_out = ea;
                    ep_out_max = mp;
                    ep_out_interval = desc[off + 6];
                }
            }
        }
        off += dlen;
    }

    product[0] = '\0';
    manuf[0] = '\0';
    if (i_prod)
        usb_get_string(addr, ep0, low_speed, i_prod, product, sizeof(product));
    if (i_manuf)
        usb_get_string(addr, ep0, low_speed, i_manuf, manuf, sizeof(manuf));
    if (product[0] == '\0')
        strcpy(product, "USB device");

    if (usb_control(addr, ep0, low_speed, 0x00, 9, cfg_value, 0, 0, 0, 0) < 0)
        return -1;

    if (g_dev_count >= USB_MAX_DEVS)
        return -1;
    struct usb_device *d = &g_devs[g_dev_count];
    memset(d, 0, sizeof(*d));
    d->used = 1;
    d->port = 0;
    strncpy(d->loc, loc, sizeof(d->loc) - 1);
    d->loc[sizeof(d->loc) - 1] = '\0';
    d->addr = addr;
    d->low_speed = low_speed;
    d->vendor = vendor;
    d->product = prod;
    d->dev_class = dev_class;
    d->dev_subclass = dev_sub;
    d->dev_proto = dev_proto;
    d->if_class = if_class;
    d->if_subclass = if_sub;
    d->if_protocol = if_proto;
    d->ep_in = ep_in;
    d->ep_out = ep_out;
    d->ep_in_max = ep_in_max;
    d->ep_in_interval = ep_in_interval;
    d->ep_out_max = ep_out_max;
    d->ep_out_interval = ep_out_interval;
    d->if_num = if_num;
    d->ep0_max = ep0;
    d->ep_evt = ep_evt;
    d->ep_evt_max = ep_evt_max;
    d->ep_bulk_in = ep_bulk_in;
    d->ep_bulk_in_max = ep_bulk_in_max;
    d->ep_bulk_out = ep_bulk_out;
    d->ep_bulk_out_max = ep_bulk_out_max;
    strncpy(d->product_name, product, sizeof(d->product_name) - 1);
    d->product_name[sizeof(d->product_name) - 1] = '\0';
    int idx = g_dev_count++;

    kprintf("[ ok ] usb: %s addr %d %04x:%04x %s [%02x/%02x/%02x]\n",
            d->loc, addr, vendor, prod, d->product_name, if_class, if_sub,
            if_proto);

    if ((dev_class == 0xE0 && dev_sub == 0x01 && dev_proto == 0x01) ||
        (if_class == 0xE0 && if_sub == 0x01 && if_proto == 0x01))
        usb_bt_attach(d, idx);

    if (if_class == 8 && if_sub == 6 && if_proto == 0x50) {
        struct usb_bulk_endpoint be;
        memset(&be, 0, sizeof(be));
        be.addr = addr;
        be.low_speed = low_speed;
        be.ep0_max = ep0;
        be.ep_in = ep_bulk_in;
        be.ep_out = ep_bulk_out;
        be.if_num = if_num;
        be.ep_in_max = ep_bulk_in_max;
        be.ep_out_max = ep_bulk_out_max;
        usb_msd_attach(&be, product);
    }

    if (if_class == 9) {
        d->is_hub = 1;
        u8 hd[16];
        int hn = usb_control(addr, ep0, low_speed, 0x80, 6, 0x2900, 0,
                             hd, 9, 1);
        int nports = 8;
        if (hn >= 3) {
            nports = hd[2];
            if (nports > 8)
                nports = 8;
        }
        d->hub_ports = nports;
        if (depth < 2 && nports > 0) {
            for (int p = 1; p <= nports; p++) {
                usb_control(addr, ep0, low_speed, 0x23, 0x03, 8, (u16)p,
                            0, 0, 0);
                u8 st_buf[4];
                int sn = usb_control(addr, ep0, low_speed, 0xA3, 0x00, 0,
                                     (u16)p, st_buf, 4, 1);
                u16 st = (sn >= 2) ? (u16)(st_buf[0] | (st_buf[1] << 8)) : 0;
                if (!(st & 1))
                    continue;
                usb_control(addr, ep0, low_speed, 0x23, 0x03, 4, (u16)p,
                            0, 0, 0);
                usb_delay_ms(25);
                usb_control(addr, ep0, low_speed, 0x23, 0x01, 4, (u16)p,
                            0, 0, 0);
                usb_delay_ms(10);
                sn = usb_control(addr, ep0, low_speed, 0xA3, 0x00, 0,
                                 (u16)p, st_buf, 4, 1);
                st = (sn >= 2) ? (u16)(st_buf[0] | (st_buf[1] << 8)) : 0;
                if (!(st & 1))
                    continue;
                char cloc[16];
                int cl = 0;
                while (loc[cl] && cl < 15) {
                    cloc[cl] = loc[cl];
                    cl++;
                }
                if (cl < 14) {
                    cloc[cl++] = '.';
                    if (p >= 10)
                        cloc[cl++] = (char)('0' + (p / 10));
                    cloc[cl++] = (char)('0' + (p % 10));
                }
                cloc[cl] = '\0';
                int child_low = (st & 0x0200) ? 1 : 0;
                if (g_next_addr < 127) {
                    int caddr = g_next_addr++;
                    if (usb_enumerate(cloc, caddr, child_low, depth + 1) != 0)
                        g_next_addr--;
                }
            }
        }
        return 0;
    }

    if (g_kbd_dev < 0 && if_class == 3 && if_sub == 1 && if_proto == 1 &&
        (ep_in & 0x80)) {
        g_kbd_dev = idx;
        g_kbd_toggle = 0;
        memset(g_prev_keys, 0, sizeof(g_prev_keys));
        memset(usb_hid_buf(), 0, 8);
        struct uhci_td *td = td_at(USB_TD_POLL);
        td_prepare(td, QH_TERM, TD_PID_IN, (u8)d->addr, (u8)(ep_in & 0x0F), 0,
                   low_speed, dma_phys(usb_hid_buf()), 8, 1);
        qh_int()->vert = dma_phys(td);
        __asm__ volatile("" ::: "memory");
    }
    return 0;
}

static int usb_port_reset(u16 port, int *low_speed)
{
    u16 sc = inw(port);
    if (!(sc & PORT_CCS))
        return -1;
    outw(port, (u16)((sc & (u16)~(PORT_CSC | PORT_PEC)) | PORT_PR));
    usb_delay_ms(25);
    sc = inw(port);
    outw(port, (u16)(sc & (u16)~PORT_PR));
    usb_delay_ms(5);
    outw(port, (u16)(inw(port) | PORT_PES | PORT_CSC));
    u64 deadline = pit_uptime_ms() + 150;
    while (!(inw(port) & PORT_PES) && pit_uptime_ms() < deadline)
        __asm__ volatile("pause");
    sc = inw(port);
    if (!(sc & PORT_PES))
        return -1;
    *low_speed = (sc & PORT_LS) ? 1 : 0;
    return 0;
}

void usb_init(void)
{
    g_ready = 0;
    g_ports = 0;
    g_dev_count = 0;
    g_kbd_dev = -1;
    g_bt_dev = -1;

    if (pci_find(UHCI_VENDOR, UHCI_DEVICE, &g_bus, &g_dev, &g_fn) != 0) {
        kprintf("[ ok ] usb: no UHCI controller found\n");
        return;
    }
    u32 bar = pci_read32(g_bus, g_dev, g_fn, UHCI_IO_BAR);
    if (!(bar & 1)) {
        kprintf("[ ok ] usb: UHCI I/O BAR at %02x:%02x.%u is not configured\n",
                g_bus, g_dev, g_fn);
        return;
    }
    g_io = (u16)(bar & ~0x1Fu);
    u16 cmd = pci_read16(g_bus, g_dev, g_fn, 0x04);
    if (!(cmd & 0x0001))
        pci_write16(g_bus, g_dev, g_fn, 0x04, (u16)(cmd | 0x0001));
    /* PIIX3 USB legacy support: turn off keyboard/mouse SMM emulation. */
    pci_write16(g_bus, g_dev, g_fn, 0xC0, 0x2000);

    outw(g_io + UHCI_CMD, 0);
    usb_delay_ms(2);
    outw(g_io + UHCI_CMD, UHCI_CMD_HCRESET);
    u64 deadline = pit_uptime_ms() + 100;
    while ((inw(g_io + UHCI_CMD) & UHCI_CMD_HCRESET) && pit_uptime_ms() < deadline)
        __asm__ volatile("pause");
    outw(g_io + UHCI_CMD, UHCI_CMD_GRESET);
    usb_delay_ms(10);
    outw(g_io + UHCI_CMD, 0);
    outw(g_io + UHCI_INTR, 0);
    outw(g_io + UHCI_STS, UHCI_STS_BITS);

    u64 frames_pa = pmm_alloc_frame();
    u64 data_pa = pmm_alloc_frame();
    if (!frames_pa || !data_pa) {
        kprintf("[ ok ] usb: cannot allocate UHCI memory\n");
        return;
    }
    g_frames = (volatile u32 *)phys_to_virt(frames_pa);
    g_data = (u8 *)phys_to_virt(data_pa);
    memset((void *)g_frames, 0, 4096);
    memset(g_data, 0, 4096);

    struct uhci_qh *qc = qh_ctrl();
    struct uhci_qh *qi = qh_int();
    qc->horiz = dma_phys(qi) | QH_TYPE;
    qc->vert = QH_TERM;
    qi->horiz = QH_TERM;
    qi->vert = QH_TERM;
    u32 qc_entry = dma_phys(qc) | QH_TYPE;
    for (int i = 0; i < 1024; i++)
        g_frames[i] = qc_entry;
    __asm__ volatile("" ::: "memory");

    outl(g_io + UHCI_FLBASE, (u32)frames_pa);
    outb(g_io + UHCI_SOFMOD, 0x40);
    outw(g_io + UHCI_FRNUM, 0);
    outw(g_io + UHCI_CMD, UHCI_CMD_CF | UHCI_CMD_MAXP64 | UHCI_CMD_RS);
    usb_delay_ms(2);
    if (inw(g_io + UHCI_STS) & UHCI_STS_HCHALTED) {
        kprintf("[ ok ] usb: UHCI at %02x:%02x.%u, io 0x%04x, controller halted\n",
                g_bus, g_dev, g_fn, g_io);
        return;
    }
    g_ready = 1;
    g_ports = 2;
    g_next_addr = 1;

    for (int p = 0; p < g_ports; p++) {
        u16 port = (u16)(g_io + (p == 0 ? UHCI_PORT1 : UHCI_PORT2));
        if (!(inw(port) & PORT_CCS))
            continue;
        int low_speed = 0;
        if (usb_port_reset(port, &low_speed) != 0)
            continue;
        if (g_next_addr < 127) {
            char loc[16];
            loc[0] = (char)('0' + (p + 1));
            loc[1] = '\0';
            int addr = g_next_addr++;
            if (usb_enumerate(loc, addr, low_speed, 0) != 0)
                g_next_addr--;
        }
    }

    kprintf("[ ok ] usb: UHCI at %02x:%02x.%u, io 0x%04x, %d port(s), %d device(s)\n",
            g_bus, g_dev, g_fn, g_io, g_ports, g_dev_count);
}

/* HID usage id (0x04..0x38) to ASCII for a US boot keyboard. */
static const char hid_normal[0x68] = {
    [0x04] = 'a', [0x05] = 'b', [0x06] = 'c', [0x07] = 'd', [0x08] = 'e',
    [0x09] = 'f', [0x0A] = 'g', [0x0B] = 'h', [0x0C] = 'i', [0x0D] = 'j',
    [0x0E] = 'k', [0x0F] = 'l', [0x10] = 'm', [0x11] = 'n', [0x12] = 'o',
    [0x13] = 'p', [0x14] = 'q', [0x15] = 'r', [0x16] = 's', [0x17] = 't',
    [0x18] = 'u', [0x19] = 'v', [0x1A] = 'w', [0x1B] = 'x', [0x1C] = 'y',
    [0x1D] = 'z', [0x1E] = '1', [0x1F] = '2', [0x20] = '3', [0x21] = '4',
    [0x22] = '5', [0x23] = '6', [0x24] = '7', [0x25] = '8', [0x26] = '9',
    [0x27] = '0', [0x28] = '\n', [0x29] = 27, [0x2A] = '\b', [0x2B] = '\t',
    [0x2C] = ' ', [0x2D] = '-', [0x2E] = '=', [0x2F] = '[', [0x30] = ']',
    [0x31] = '\\', [0x33] = ';', [0x34] = '\'', [0x35] = '`', [0x36] = ',',
    [0x37] = '.', [0x38] = '/',
};

static const char hid_shift[0x68] = {
    [0x04] = 'A', [0x05] = 'B', [0x06] = 'C', [0x07] = 'D', [0x08] = 'E',
    [0x09] = 'F', [0x0A] = 'G', [0x0B] = 'H', [0x0C] = 'I', [0x0D] = 'J',
    [0x0E] = 'K', [0x0F] = 'L', [0x10] = 'M', [0x11] = 'N', [0x12] = 'O',
    [0x13] = 'P', [0x14] = 'Q', [0x15] = 'R', [0x16] = 'S', [0x17] = 'T',
    [0x18] = 'U', [0x19] = 'V', [0x1A] = 'W', [0x1B] = 'X', [0x1C] = 'Y',
    [0x1D] = 'Z', [0x1E] = '!', [0x1F] = '@', [0x20] = '#', [0x21] = '$',
    [0x22] = '%', [0x23] = '^', [0x24] = '&', [0x25] = '*', [0x26] = '(',
    [0x27] = ')', [0x28] = '\n', [0x29] = 27, [0x2A] = '\b', [0x2B] = '\t',
    [0x2C] = ' ', [0x2D] = '_', [0x2E] = '+', [0x2F] = '{', [0x30] = '}',
    [0x31] = '|', [0x33] = ':', [0x34] = '"', [0x35] = '~', [0x36] = '<',
    [0x37] = '>', [0x38] = '?',
};

static void usb_hid_keyboard_report(const u8 *rep)
{
    u8 mods = rep[0];
    u8 keys[6];
    memcpy(keys, rep + 2, 6);
    int shift = (mods & 0x22) != 0;
    for (int i = 0; i < 6; i++) {
        u8 k = keys[i];
        if (!k)
            continue;
        int seen = 0;
        for (int j = 0; j < 6; j++) {
            if (g_prev_keys[j] == k) {
                seen = 1;
                break;
            }
        }
        if (seen)
            continue;
        if (k < 0x68) {
            char c = shift ? hid_shift[k] : hid_normal[k];
            if (c)
                input_push(c);
        }
    }
    memcpy(g_prev_keys, keys, 6);
}

void usb_poll(void)
{
    if (!g_ready || g_kbd_dev < 0)
        return;
    u64 flags = irq_save();
    struct uhci_td *td = td_at(USB_TD_POLL);
    u32 st = td->status;
    if (st & TD_ACTIVE) {
        irq_restore(flags);
        return;
    }
    struct usb_device *d = &g_devs[g_kbd_dev];
    if (!(st & (TD_STALLED | TD_DBERR | TD_BABBLE | TD_CRC | TD_BITSTUFF))) {
        if (!(st & TD_NAK)) {
            int got = (int)((st & 0x7FFu) + 1u) & 0x7FF;
            if (got >= 3)
                usb_hid_keyboard_report(usb_hid_buf());
            g_kbd_toggle ^= 1;
        }
    }
    td_prepare(td, QH_TERM, TD_PID_IN, (u8)d->addr, (u8)(d->ep_in & 0x0F),
               g_kbd_toggle, d->low_speed, dma_phys(usb_hid_buf()), 8, 1);
    irq_restore(flags);
}

void usb_list(void)
{
    if (!g_ready) {
        kprintf("lsusb: no UHCI controller found\n");
        return;
    }
    if (g_dev_count == 0) {
        kprintf("lsusb: no USB devices found\n");
        return;
    }
    for (int i = 0; i < g_dev_count; i++) {
        struct usb_device *d = &g_devs[i];
        if (!d->used)
            continue;
        kprintf("lsusb: %s addr %d %04x:%04x %s [%02x/%02x/%02x]\n",
                d->loc, d->addr, d->vendor, d->product, d->product_name,
                d->if_class, d->if_subclass, d->if_protocol);
    }
}
