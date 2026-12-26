/* SPDX-License-Identifier: GPL-2.0-only */
#include "bt.h"
#include "printf.h"
#include "string.h"
#include "pit.h"

/*
 * Bluetooth stack:
 *  - HCI: command/event transport with a built-in virtual controller and a
 *    simulated remote device (the test peer), plus a USB HCI transport hook.
 *  - L2CAP: signaling (connection/configuration/disconnect/echo) and up to
 *    six data channels.
 *  - SDP: the client issues a Service Search and Service Attribute request;
 *    the test peer answers with a Serial Port (0x1101) record named
 *    "QimingOS RFCOMM" on RFCOMM channel 1 (PSM 0x0003).
 *  - RFCOMM: opens DLCI 0 (multiplexer control) and DLCI 2 (channel 1) with
 *    SABM/UA and sends a UIH frame that the test peer echoes back.
 */

#define BT_HCI_CMD_PKT 0x01
#define BT_HCI_ACL_PKT 0x02
#define BT_HCI_EVT_PKT 0x04

#define BT_OP_RESET 0x0C03
#define BT_OP_SET_EVENT_MASK 0x0C01
#define BT_OP_READ_LOCAL_VERSION 0x1001
#define BT_OP_READ_BD_ADDR 0x1009

#define BT_EVT_QUEUE 8
#define BT_EVT_MAX 260
#define BT_L2_MAX 6
#define BT_L2_RX 1024

#define BT_L2_CLOSED 0
#define BT_L2_CONNECT 1
#define BT_L2_CONFIG 2
#define BT_L2_OPEN 3

#define BT_L2_CID_SIGNALING 0x0001

struct l2_chan {
    int used;
    u16 scid;
    u16 dcid;
    u16 psm;
    int state;
    int cfg_req_seen;
    int cfg_rsp_seen;
    u16 rxlen;
    u8 rxbuf[BT_L2_RX];
};

struct peer_chan {
    int used;
    u16 rcid;
    u16 host_cid;
    u16 psm;
};

static const struct bt_transport g_virt_transport;
static const struct bt_transport *g_usb_transport;
static const struct bt_transport *g_tr;
static int g_up;
static u8 g_bd_addr[6];
static u8 g_hci_ver;
static u8 g_lmp_ver;
static u16 g_manufacturer;

/* Event queue entries are [event_code][plen][params...] (no packet type). */
static u8 g_evt[BT_EVT_QUEUE][BT_EVT_MAX];
static u16 g_evt_len[BT_EVT_QUEUE];
static int g_evt_head;
static int g_evt_tail;
static int g_evt_count;

static struct l2_chan g_chans[BT_L2_MAX];
static u8 g_sig_id = 1;
static u16 g_sdp_tid = 1;

static struct peer_chan g_peers[BT_L2_MAX];
static u8 g_peer_id = 0x80;

static void l2_input(const u8 *p, u16 len);
static int bt_acl_send(u16 cid, const u8 *data, u16 len);

static u16 get_le16(const u8 *p)
{
    return (u16)(p[0] | (p[1] << 8));
}

static u16 get_be16(const u8 *p)
{
    return (u16)((p[0] << 8) | p[1]);
}

static u32 get_be32(const u8 *p)
{
    return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
}

static void put_le16(u8 *p, u16 v)
{
    p[0] = (u8)v;
    p[1] = (u8)(v >> 8);
}

static void put_be16(u8 *p, u16 v)
{
    p[0] = (u8)(v >> 8);
    p[1] = (u8)v;
}

static void evt_push(const u8 *ev, u16 len)
{
    if (len > BT_EVT_MAX)
        len = BT_EVT_MAX;
    if (g_evt_count >= BT_EVT_QUEUE)
        return;
    memcpy(g_evt[g_evt_head], ev, len);
    g_evt_len[g_evt_head] = len;
    g_evt_head = (g_evt_head + 1) % BT_EVT_QUEUE;
    g_evt_count++;
}

static int evt_pop(u8 *out, u16 *len)
{
    if (g_evt_count == 0)
        return 0;
    u16 n = g_evt_len[g_evt_tail];
    memcpy(out, g_evt[g_evt_tail], n);
    *len = n;
    g_evt_tail = (g_evt_tail + 1) % BT_EVT_QUEUE;
    g_evt_count--;
    return 1;
}

static void evt_clear(void)
{
    g_evt_head = 0;
    g_evt_tail = 0;
    g_evt_count = 0;
}

void bt_register_transport(const struct bt_transport *t)
{
    if (t)
        g_usb_transport = t;
}

void bt_rx_hci(const u8 *pkt, u16 len)
{
    if (len < 2)
        return;
    if (pkt[0] == BT_HCI_EVT_PKT) {
        evt_push(pkt + 1, (u16)(len - 1));
    } else if (pkt[0] == BT_HCI_ACL_PKT && len >= 9) {
        u16 dlen = get_le16(pkt + 3);
        if (dlen >= 4 && (u32)dlen + 5 <= len)
            l2_input(pkt + 5, dlen);
    }
}

static int hci_cmd(u16 op, const u8 *params, u8 plen, u8 *out, u16 *outlen)
{
    u8 pkt[260];
    u8 ev[BT_EVT_MAX];
    u16 elen;

    if (!g_tr || !g_tr->send)
        return -1;
    pkt[0] = BT_HCI_CMD_PKT;
    put_le16(pkt + 1, op);
    pkt[3] = plen;
    if (plen && params)
        memcpy(pkt + 4, params, plen);
    if (g_tr->send(pkt, (u16)(4 + plen)) != 0)
        return -1;
    u64 deadline = pit_uptime_ms() + 1000;
    for (;;) {
        while (evt_pop(ev, &elen)) {
            if (elen < 2)
                continue;
            if (ev[0] == 0x0E && elen >= 6) {
                u16 eop = get_le16(ev + 3);
                if (eop == op) {
                    u16 n = (u16)(elen - 5);
                    if (out && outlen) {
                        u16 cap = *outlen;
                        if (n > cap)
                            n = cap;
                        memcpy(out, ev + 5, n);
                        *outlen = n;
                    }
                    return 0;
                }
            } else if (ev[0] == 0x0F && elen >= 6) {
                u16 eop = get_le16(ev + 3);
                if (eop == op) {
                    if (out && outlen) {
                        out[0] = ev[5];
                        *outlen = 1;
                    }
                    return 0;
                }
            }
        }
        if (g_tr->pump)
            g_tr->pump();
        if (pit_uptime_ms() >= deadline)
            return -1;
        __asm__ volatile("pause");
    }
}

/* ---- L2CAP ------------------------------------------------------------ */

static struct l2_chan *l2_find_scid(u16 scid)
{
    for (int i = 0; i < BT_L2_MAX; i++) {
        struct l2_chan *c = &g_chans[i];
        if (c->used && c->scid == scid)
            return c;
    }
    return 0;
}

static struct l2_chan *l2_find_dcid(u16 dcid)
{
    if (dcid == 0)
        return 0;
    for (int i = 0; i < BT_L2_MAX; i++) {
        struct l2_chan *c = &g_chans[i];
        if (c->used && c->state >= BT_L2_CONFIG && c->dcid == dcid)
            return c;
    }
    return 0;
}

static void l2_try_open(struct l2_chan *c)
{
    if (c->used && c->state >= BT_L2_CONFIG && c->cfg_req_seen &&
        c->cfg_rsp_seen)
        c->state = BT_L2_OPEN;
}

static void l2_sig_send(u8 code, u8 id, const u8 *params, u16 plen)
{
    u8 sig[160];
    if (plen > 140)
        return;
    sig[0] = code;
    sig[1] = id;
    put_le16(sig + 2, plen);
    if (plen && params)
        memcpy(sig + 4, params, plen);
    bt_acl_send(BT_L2_CID_SIGNALING, sig, (u16)(4 + plen));
}

static void l2_signal_input(u8 code, u8 id, const u8 *p, u16 plen)
{
    switch (code) {
    case 0x03: { /* Connection Response */
        if (plen < 8)
            return;
        u16 dcid = get_le16(p);
        u16 scid = get_le16(p + 2);
        u16 result = get_le16(p + 4);
        struct l2_chan *c = l2_find_scid(dcid);
        if (!c || result != 0)
            return;
        c->dcid = scid;
        if (c->state == BT_L2_CONNECT)
            c->state = BT_L2_CONFIG;
        u8 q[4];
        put_le16(q, c->dcid);
        put_le16(q + 2, 0);
        l2_sig_send(0x04, g_sig_id++, q, 4);
        break;
    }
    case 0x04: { /* Configure Request */
        if (plen < 2)
            return;
        u16 dcid = get_le16(p);
        struct l2_chan *c = l2_find_scid(dcid);
        if (!c)
            return;
        u8 q[8];
        put_le16(q, c->scid);
        put_le16(q + 2, 0);
        put_le16(q + 4, 0);
        l2_sig_send(0x05, g_sig_id++, q, 6);
        c->cfg_req_seen = 1;
        l2_try_open(c);
        break;
    }
    case 0x05: { /* Configure Response */
        if (plen < 6)
            return;
        u16 scid = get_le16(p);
        u16 result = get_le16(p + 4);
        struct l2_chan *c = l2_find_dcid(scid);
        if (!c || result != 0)
            return;
        c->cfg_rsp_seen = 1;
        l2_try_open(c);
        break;
    }
    case 0x06: { /* Disconnect Request */
        if (plen < 4)
            return;
        u16 dcid = get_le16(p);
        u16 scid = get_le16(p + 2);
        u8 q[4];
        put_le16(q, dcid);
        put_le16(q + 2, scid);
        l2_sig_send(0x07, id, q, 4);
        struct l2_chan *c = l2_find_scid(dcid);
        if (!c)
            c = l2_find_scid(scid);
        if (c)
            c->used = 0;
        break;
    }
    case 0x08: { /* Echo Request */
        if (plen <= 140)
            l2_sig_send(0x09, id, p, plen);
        break;
    }
    default:
        break;
    }
}

static void l2_input(const u8 *p, u16 len)
{
    if (len < 4)
        return;
    u16 l2len = get_le16(p);
    u16 cid = get_le16(p + 2);
    if ((u32)l2len + 4 > len)
        l2len = (u16)(len - 4);
    const u8 *pl = p + 4;
    if (cid == BT_L2_CID_SIGNALING) {
        u16 off = 0;
        while (off + 4 <= l2len) {
            u8 code = pl[off];
            u8 id = pl[off + 1];
            u16 slen = get_le16(pl + off + 2);
            if ((u32)off + 4 + slen > l2len)
                break;
            l2_signal_input(code, id, pl + off + 4, slen);
            off = (u16)(off + 4 + slen);
        }
        return;
    }
    struct l2_chan *c = l2_find_scid(cid);
    if (!c)
        return;
    if (c->rxlen == 0) {
        u16 n = l2len;
        if (n > BT_L2_RX)
            n = BT_L2_RX;
        memcpy(c->rxbuf, pl, n);
        c->rxlen = n;
    }
}

static int bt_acl_send(u16 cid, const u8 *data, u16 len)
{
    u8 pkt[600];
    if (!g_tr || !g_tr->send || len > 560)
        return -1;
    u16 dlen = (u16)(len + 4);
    pkt[0] = BT_HCI_ACL_PKT;
    pkt[1] = 0x01; /* ACL handle 1, PB=2 (first non-flushable fragment) */
    pkt[2] = 0x20;
    put_le16(pkt + 3, dlen);
    put_le16(pkt + 5, len);
    put_le16(pkt + 7, cid);
    memcpy(pkt + 9, data, len);
    return g_tr->send(pkt, (u16)(9 + len));
}

static struct l2_chan *l2_alloc(u16 psm)
{
    for (int i = 0; i < BT_L2_MAX; i++) {
        struct l2_chan *c = &g_chans[i];
        if (c->used)
            continue;
        memset(c, 0, sizeof(*c));
        c->used = 1;
        c->psm = psm;
        c->scid = (u16)(0x0060 + i);
        c->state = BT_L2_CONNECT;
        return c;
    }
    return 0;
}

static int l2_open(u16 psm, u16 *out_cid)
{
    if (!g_up)
        return -1;
    struct l2_chan *c = l2_alloc(psm);
    if (!c)
        return -1;
    u8 q[4];
    put_le16(q, psm);
    put_le16(q + 2, c->scid);
    l2_sig_send(0x02, g_sig_id++, q, 4);
    u64 deadline = pit_uptime_ms() + 2000;
    while (pit_uptime_ms() < deadline) {
        if (c->state == BT_L2_OPEN) {
            *out_cid = c->scid;
            return 0;
        }
        if (g_tr && g_tr->pump)
            g_tr->pump();
        __asm__ volatile("pause");
    }
    c->used = 0;
    return -1;
}

static int l2_send(u16 scid, const u8 *data, u16 len)
{
    struct l2_chan *c = l2_find_scid(scid);
    if (!c || c->state != BT_L2_OPEN)
        return -1;
    return bt_acl_send(c->dcid, data, len);
}

static int l2_recv(u16 scid, u8 *buf, u16 max, u16 *outlen, u32 timeout_ms)
{
    struct l2_chan *c = l2_find_scid(scid);
    if (!c)
        return -1;
    u64 deadline = pit_uptime_ms() + timeout_ms;
    for (;;) {
        if (c->rxlen > 0) {
            u16 n = c->rxlen;
            if (n > max)
                n = max;
            memcpy(buf, c->rxbuf, n);
            *outlen = n;
            c->rxlen = 0;
            return 0;
        }
        if (g_tr && g_tr->pump)
            g_tr->pump();
        if (pit_uptime_ms() >= deadline)
            return -1;
        __asm__ volatile("pause");
    }
}

static void l2_close(u16 scid)
{
    struct l2_chan *c = l2_find_scid(scid);
    if (!c)
        return;
    if (c->state == BT_L2_OPEN || c->state == BT_L2_CONFIG) {
        u8 q[4];
        put_le16(q, c->dcid);
        put_le16(q + 2, c->scid);
        l2_sig_send(0x06, g_sig_id++, q, 4);
    }
    c->used = 0;
}

/* ---- simulated remote device ------------------------------------------ */

static struct peer_chan *peer_find_rcid(u16 rcid)
{
    for (int i = 0; i < BT_L2_MAX; i++) {
        if (g_peers[i].used && g_peers[i].rcid == rcid)
            return &g_peers[i];
    }
    return 0;
}

static struct peer_chan *peer_find_host_cid(u16 host_cid)
{
    for (int i = 0; i < BT_L2_MAX; i++) {
        if (g_peers[i].used && g_peers[i].host_cid == host_cid)
            return &g_peers[i];
    }
    return 0;
}

static void peer_send_l2(u16 host_cid, const u8 *data, u16 len)
{
    u8 pkt[600];
    if (len > 560)
        return;
    u16 dlen = (u16)(len + 4);
    pkt[0] = BT_HCI_ACL_PKT;
    pkt[1] = 0x01;
    pkt[2] = 0x20;
    put_le16(pkt + 3, dlen);
    put_le16(pkt + 5, len);
    put_le16(pkt + 7, host_cid);
    memcpy(pkt + 9, data, len);
    bt_rx_hci(pkt, (u16)(9 + len));
}

static void peer_send_sig(u16 host_cid, u8 code, u8 id, const u8 *params,
                          u16 plen)
{
    u8 sig[160];
    if (plen > 140)
        return;
    sig[0] = code;
    sig[1] = id;
    put_le16(sig + 2, plen);
    if (plen && params)
        memcpy(sig + 4, params, plen);
    (void)host_cid;
    peer_send_l2(BT_L2_CID_SIGNALING, sig, (u16)(4 + plen));
}

static void peer_signal(const u8 *p, u16 plen)
{
    if (plen < 4)
        return;
    u8 code = p[0];
    u8 id = p[1];
    u16 slen = get_le16(p + 2);
    if ((u32)slen + 4 > plen)
        slen = (u16)(plen - 4);
    const u8 *q = p + 4;
    switch (code) {
    case 0x02: { /* Connection Request */
        if (slen < 4)
            return;
        u16 psm = get_le16(q);
        u16 host_cid = get_le16(q + 2);
        struct peer_chan *pc = 0;
        for (int i = 0; i < BT_L2_MAX; i++) {
            if (!g_peers[i].used) {
                pc = &g_peers[i];
                memset(pc, 0, sizeof(*pc));
                pc->used = 1;
                pc->rcid = (u16)(0x0040 + i);
                pc->host_cid = host_cid;
                pc->psm = psm;
                break;
            }
        }
        if (!pc)
            return;
        u8 r[8];
        put_le16(r, host_cid);
        put_le16(r + 2, pc->rcid);
        put_le16(r + 4, 0);
        put_le16(r + 6, 0);
        peer_send_sig(host_cid, 0x03, id, r, 8);
        u8 cf[4];
        put_le16(cf, host_cid);
        put_le16(cf + 2, 0);
        peer_send_sig(host_cid, 0x04, g_peer_id++, cf, 4);
        break;
    }
    case 0x04: { /* Configure Request (host -> peer) */
        if (slen < 2)
            return;
        u16 dcid = get_le16(q);
        struct peer_chan *pc = peer_find_rcid(dcid);
        if (!pc)
            return;
        u8 r[8];
        put_le16(r, pc->rcid);
        put_le16(r + 2, 0);
        put_le16(r + 4, 0);
        peer_send_sig(pc->host_cid, 0x05, g_peer_id++, r, 6);
        break;
    }
    case 0x05: /* Configure Response (host -> peer) */
        break;
    case 0x06: { /* Disconnect Request */
        if (slen < 4)
            return;
        u16 dcid = get_le16(q);
        u16 scid = get_le16(q + 2);
        struct peer_chan *pc = peer_find_rcid(dcid);
        if (!pc)
            pc = peer_find_host_cid(scid);
        u8 r[4];
        put_le16(r, dcid);
        put_le16(r + 2, scid);
        peer_send_sig(pc ? pc->host_cid : 0, 0x07, id, r, 4);
        if (pc)
            pc->used = 0;
        break;
    }
    case 0x08: /* Echo Request */
        if (slen <= 140) {
            u16 hc = 0;
            for (int i = 0; i < BT_L2_MAX; i++) {
                if (g_peers[i].used) {
                    hc = g_peers[i].host_cid;
                    break;
                }
            }
            peer_send_sig(hc, 0x09, id, q, slen);
        }
        break;
    default:
        break;
    }
}

static void peer_sdp(u16 host_cid, const u8 *req, u16 len)
{
    if (len < 5)
        return;
    u8 tid = req[0];
    u8 pdu = req[1];
    u8 out[200];
    u16 olen = 0;

    if (pdu == 0x02) { /* Service Search Request */
        out[0] = tid;
        out[1] = 0x03;
        put_be16(out + 2, 9);
        put_be16(out + 4, 1);
        put_be16(out + 6, 1);
        out[8] = 0x00;
        out[9] = 0x01;
        out[10] = 0x00;
        out[11] = 0x00;
        out[12] = 0x00;
        olen = 13;
    } else if (pdu == 0x04) { /* Service Attribute Request */
        u8 list[120];
        u16 l = 0;
        /* Attribute 0x0000: ServiceRecordHandle = 0x00010000 */
        list[l++] = 0x00;
        list[l++] = 0x00;
        list[l++] = 0x0C;
        list[l++] = 0x00;
        list[l++] = 0x01;
        list[l++] = 0x00;
        list[l++] = 0x00;
        /* Attribute 0x0004: ProtocolDescriptorList */
        {
            u8 inner[32];
            u16 il = 0;
            inner[il++] = 0x35;
            inner[il++] = 0x06;
            inner[il++] = 0x19;
            inner[il++] = 0x01;
            inner[il++] = 0x00;
            inner[il++] = 0x0A;
            inner[il++] = 0x00;
            inner[il++] = 0x03;
            inner[il++] = 0x35;
            inner[il++] = 0x05;
            inner[il++] = 0x19;
            inner[il++] = 0x00;
            inner[il++] = 0x03;
            inner[il++] = 0x09;
            inner[il++] = 0x01;
            list[l++] = 0x00;
            list[l++] = 0x04;
            list[l++] = 0x35;
            list[l++] = (u8)il;
            memcpy(list + l, inner, il);
            l += il;
        }
        /* Attribute 0x0009: BluetoothProfileDescriptorList */
        list[l++] = 0x00;
        list[l++] = 0x09;
        list[l++] = 0x35;
        list[l++] = 0x08;
        list[l++] = 0x35;
        list[l++] = 0x06;
        list[l++] = 0x19;
        list[l++] = 0x11;
        list[l++] = 0x01;
        list[l++] = 0x0A;
        list[l++] = 0x01;
        list[l++] = 0x00;
        /* Attribute 0x0100: ServiceName */
        {
            const char *name = "QimingOS RFCOMM";
            u16 nl = (u16)strlen(name);
            list[l++] = 0x01;
            list[l++] = 0x00;
            list[l++] = 0x25;
            list[l++] = (u8)nl;
            memcpy(list + l, name, nl);
            l += nl;
        }
        u8 attr[140];
        u16 al = 0;
        attr[al++] = 0x35;
        attr[al++] = (u8)l;
        memcpy(attr + al, list, l);
        al += l;
        out[0] = tid;
        out[1] = 0x05;
        put_be16(out + 2, (u16)(2 + al + 1));
        put_be16(out + 4, (u16)(al + 1));
        memcpy(out + 6, attr, al);
        out[6 + al] = 0x00;
        olen = (u16)(7 + al);
    } else {
        return;
    }
    peer_send_l2(host_cid, out, olen);
}

static void peer_rfcomm(u16 host_cid, const u8 *req, u16 len)
{
    if (len < 2)
        return;
    u8 addr = req[0];
    u8 ctrl = req[1];
    u8 raddr = (u8)((addr & 0xFC) | 0x01);
    u8 base = (u8)(ctrl & 0xEF);
    if (base == 0x2F) { /* SABM -> UA */
        u8 out[2];
        out[0] = raddr;
        out[1] = 0x73;
        peer_send_l2(host_cid, out, 2);
    } else if (base == 0xEF) { /* UIH data -> echo */
        if (len < 3)
            return;
        u16 off;
        u16 flen;
        u8 b = req[2];
        if (b & 1) {
            flen = (u16)(b >> 1);
            off = 3;
        } else {
            if (len < 4)
                return;
            flen = (u16)((b >> 1) | (req[3] << 7));
            off = 4;
        }
        if ((u32)off + flen > len)
            flen = (u16)(len - off);
        if (flen > 280)
            return;
        u8 out[300];
        u16 o = 0;
        out[o++] = raddr;
        out[o++] = 0xEF;
        if (flen <= 127) {
            out[o++] = (u8)((flen << 1) | 1);
        } else {
            out[o++] = (u8)((flen & 0x7F) << 1);
            out[o++] = (u8)(flen >> 7);
        }
        memcpy(out + o, req + off, flen);
        o += flen;
        peer_send_l2(host_cid, out, o);
    } else if (base == 0x43) { /* DISC -> UA */
        u8 out[2];
        out[0] = raddr;
        out[1] = 0x73;
        peer_send_l2(host_cid, out, 2);
    }
}

static void peer_acl(const u8 *l2, u16 len)
{
    if (len < 4)
        return;
    u16 l2len = get_le16(l2);
    u16 cid = get_le16(l2 + 2);
    if ((u32)l2len + 4 > len)
        l2len = (u16)(len - 4);
    const u8 *pl = l2 + 4;
    if (cid == BT_L2_CID_SIGNALING) {
        peer_signal(pl, l2len);
        return;
    }
    struct peer_chan *pc = peer_find_rcid(cid);
    if (!pc)
        return;
    if (pc->psm == 0x0001)
        peer_sdp(pc->host_cid, pl, l2len);
    else if (pc->psm == 0x0003)
        peer_rfcomm(pc->host_cid, pl, l2len);
}

/* ---- virtual HCI controller ------------------------------------------- */

static void virt_cmd_complete(u16 op, const u8 *ret, u8 rlen)
{
    u8 ev[BT_EVT_MAX];
    ev[0] = 0x0E;
    ev[1] = (u8)(3 + rlen);
    ev[2] = 1;
    put_le16(ev + 3, op);
    if (rlen)
        memcpy(ev + 5, ret, rlen);
    evt_push(ev, (u16)(5 + rlen));
}

static int virt_send(const u8 *pkt, u16 len)
{
    if (len < 1)
        return -1;
    if (pkt[0] == BT_HCI_CMD_PKT) {
        if (len < 4)
            return -1;
        u16 op = get_le16(pkt + 1);
        u8 ret[16];
        u8 rlen = 1;
        memset(ret, 0, sizeof(ret));
        switch (op) {
        case BT_OP_RESET:
        case BT_OP_SET_EVENT_MASK:
            rlen = 1;
            break;
        case BT_OP_READ_LOCAL_VERSION:
            ret[1] = 0x0C;
            ret[2] = 0x00;
            ret[3] = 0x00;
            ret[4] = 0x0C;
            ret[5] = 0x51;
            ret[6] = 0x00;
            ret[7] = 0x49;
            ret[8] = 0x51;
            rlen = 9;
            break;
        case BT_OP_READ_BD_ADDR:
            ret[1] = 0x01;
            ret[2] = 0x00;
            ret[3] = 0x00;
            ret[4] = 0x49;
            ret[5] = 0x51;
            ret[6] = 0x02;
            rlen = 7;
            break;
        default:
            ret[0] = 0x01;
            rlen = 1;
            break;
        }
        virt_cmd_complete(op, ret, rlen);
        return 0;
    }
    if (pkt[0] == BT_HCI_ACL_PKT) {
        if (len < 9)
            return -1;
        u16 dlen = get_le16(pkt + 3);
        if ((u32)dlen + 5 > len)
            return -1;
        peer_acl(pkt + 5, dlen);
        return 0;
    }
    return 0;
}

static const struct bt_transport g_virt_transport = {
    "virtual HCI",
    virt_send,
    0,
};

/* ---- SDP helpers and shell commands ----------------------------------- */

static int sdp_de_header(const u8 *p, u16 rem, u16 *hdr, u32 *dlen, u8 *type)
{
    if (rem < 1)
        return -1;
    u8 h = p[0];
    *type = (u8)(h >> 3);
    u8 sz = (u8)(h & 7);
    if (sz <= 4) {
        *hdr = 1;
        *dlen = sz;
        return (rem >= 1 + *dlen) ? 0 : -1;
    }
    if (sz == 5) {
        if (rem < 2)
            return -1;
        *hdr = 2;
        *dlen = p[1];
        return (rem >= 2 + *dlen) ? 0 : -1;
    }
    if (sz == 6) {
        if (rem < 3)
            return -1;
        *hdr = 3;
        *dlen = (u32)(p[1] | (p[2] << 8));
        return (rem >= 3 + *dlen) ? 0 : -1;
    }
    if (sz == 7) {
        if (rem < 5)
            return -1;
        *hdr = 5;
        *dlen = ((u32)p[1] << 24) | ((u32)p[2] << 16) | ((u32)p[3] << 8) |
                p[4];
        return (rem >= 5 + *dlen) ? 0 : -1;
    }
    return -1;
}

void bt_cmd_sdp(void)
{
    if (!g_up) {
        kprintf("bt: controller not initialised\n");
        return;
    }
    u16 cid = 0;
    if (l2_open(0x0001, &cid) != 0) {
        kprintf("bt: sdp: L2CAP connect failed\n");
        return;
    }
    kprintf("bt: sdp: PSM 0x0001 channel 0x%04x open\n", cid);

    u8 req[64];
    u16 tid = g_sdp_tid++;
    u8 resp[256];
    u16 got = 0;
    /* Service Search Request for the Serial Port service (UUID 0x1101). */
    req[0] = (u8)tid;
    req[1] = 0x02;
    put_be16(req + 2, 9);
    req[4] = 0x35;
    req[5] = 0x03;
    req[6] = 0x19;
    req[7] = 0x11;
    req[8] = 0x01;
    put_be16(req + 9, 1);
    req[11] = 0x00;
    if (l2_send(cid, req, 12) != 0) {
        kprintf("bt: sdp: send failed\n");
        l2_close(cid);
        return;
    }
    if (l2_recv(cid, resp, (u16)sizeof(resp), &got, 2000) != 0 || got < 8 ||
        resp[1] != 0x03) {
        kprintf("bt: sdp: no service search response\n");
        l2_close(cid);
        return;
    }
    u16 total = get_be16(resp + 4);
    u16 current = get_be16(resp + 6);
    if (total == 0 || current == 0 || got < 12) {
        kprintf("bt: sdp: 0 service(s) found\n");
        l2_close(cid);
        return;
    }
    u32 handle = get_be32(resp + 8);
    kprintf("bt: sdp: service search: %u record(s), handle 0x%08x\n", total,
            handle);

    /* Service Attribute Request for attributes 0x0000 and 0x0100. */
    tid = g_sdp_tid++;
    req[0] = (u8)tid;
    req[1] = 0x04;
    put_be16(req + 2, 13);
    req[4] = (u8)(handle >> 24);
    req[5] = (u8)(handle >> 16);
    req[6] = (u8)(handle >> 8);
    req[7] = (u8)handle;
    put_be16(req + 8, 0x0200);
    req[10] = 0x35;
    req[11] = 0x04;
    req[12] = 0x00;
    req[13] = 0x00;
    req[14] = 0x01;
    req[15] = 0x00;
    req[16] = 0x00;
    if (l2_send(cid, req, 17) != 0) {
        kprintf("bt: sdp: send failed\n");
        l2_close(cid);
        return;
    }
    if (l2_recv(cid, resp, (u16)sizeof(resp), &got, 2000) != 0 || got < 8 ||
        resp[1] != 0x05) {
        kprintf("bt: sdp: no attribute response\n");
        l2_close(cid);
        return;
    }
    u16 bcount = get_be16(resp + 4);
    if ((u32)bcount + 6 > got)
        bcount = (u16)(got - 6);
    const u8 *lp = resp + 6;
    u16 hdr;
    u32 dl;
    u8 dt;
    if (sdp_de_header(lp, bcount, &hdr, &dl, &dt) != 0 || dt != 6) {
        kprintf("bt: sdp: bad attribute list\n");
        l2_close(cid);
        return;
    }
    const u8 *ap = lp + hdr;
    u32 arem = dl;
    char name[32];
    name[0] = '\0';
    u32 rec = 0;
    int have_rec = 0;
    while (arem >= 2) {
        u16 aid = get_be16(ap);
        ap += 2;
        arem -= 2;
        u16 ah;
        u32 avl;
        u8 at;
        if (sdp_de_header(ap, (u16)arem, &ah, &avl, &at) != 0)
            break;
        if (aid == 0x0000 && at == 1 && avl == 4) {
            rec = get_be32(ap + ah);
            have_rec = 1;
        } else if (aid == 0x0100 && at == 4) {
            u32 n = avl;
            if (n >= sizeof(name))
                n = sizeof(name) - 1;
            memcpy(name, ap + ah, n);
            name[n] = '\0';
        }
        ap += ah + avl;
        arem -= ah + avl;
    }
    if (have_rec)
        handle = rec;
    if (name[0])
        kprintf("bt: sdp: service 0x%08x \"%s\"\n", handle, name);
    else
        kprintf("bt: sdp: service 0x%08x\n", handle);
    kprintf("bt: sdp: ok (%u service(s) found)\n", total);
    l2_close(cid);
}

static u8 rfcomm_addr(u8 dlci, int cr)
{
    return (u8)((dlci << 2) | (cr ? 0x02 : 0) | 0x01);
}

static int rfcomm_sabm(u16 cid, u8 dlci)
{
    u8 f[2];
    f[0] = rfcomm_addr(dlci, 1);
    f[1] = 0x3F;
    if (l2_send(cid, f, 2) != 0)
        return -1;
    u64 deadline = pit_uptime_ms() + 1500;
    while (pit_uptime_ms() < deadline) {
        u32 left = (u32)(deadline - pit_uptime_ms());
        u8 rx[64];
        u16 n = 0;
        if (l2_recv(cid, rx, (u16)sizeof(rx), &n, left ? left : 1) != 0)
            break;
        if (n < 2)
            continue;
        if (((rx[0] >> 2) & 0x3F) == dlci && (rx[1] & 0xEF) == 0x63)
            return 0;
    }
    return -1;
}

static int rfcomm_send_uih(u16 cid, u8 dlci, const u8 *data, u16 len)
{
    u8 f[260];
    u16 o = 0;
    if (len > 240)
        return -1;
    f[o++] = rfcomm_addr(dlci, 1);
    f[o++] = 0xEF;
    if (len <= 127) {
        f[o++] = (u8)((len << 1) | 1);
    } else {
        f[o++] = (u8)((len & 0x7F) << 1);
        f[o++] = (u8)(len >> 7);
    }
    memcpy(f + o, data, len);
    o += len;
    return l2_send(cid, f, o);
}

static int rfcomm_read_uih(u16 cid, u8 *dlci_out, u8 *data, u16 max, u16 *got,
                           u32 timeout)
{
    u8 rx[300];
    u16 n = 0;
    if (l2_recv(cid, rx, (u16)sizeof(rx), &n, timeout) != 0 || n < 3)
        return -1;
    u8 base = (u8)(rx[1] & 0xEF);
    if (base != 0xEF)
        return -1;
    u16 off;
    u16 flen;
    u8 b = rx[2];
    if (b & 1) {
        flen = (u16)(b >> 1);
        off = 3;
    } else {
        if (n < 4)
            return -1;
        flen = (u16)((b >> 1) | (rx[3] << 7));
        off = 4;
    }
    if ((u32)off + flen > n)
        flen = (u16)(n - off);
    if (flen > max)
        flen = max;
    memcpy(data, rx + off, flen);
    *got = flen;
    *dlci_out = (u8)((rx[0] >> 2) & 0x3F);
    return 0;
}

void bt_cmd_rfcomm(void)
{
    if (!g_up) {
        kprintf("bt: controller not initialised\n");
        return;
    }
    u16 cid = 0;
    if (l2_open(0x0003, &cid) != 0) {
        kprintf("bt: rfcomm: L2CAP connect failed\n");
        return;
    }
    kprintf("bt: rfcomm: PSM 0x0003 channel 0x%04x open\n", cid);
    if (rfcomm_sabm(cid, 0) != 0) {
        kprintf("bt: rfcomm: DLCI 0 SABM failed\n");
        l2_close(cid);
        return;
    }
    kprintf("bt: rfcomm: DLCI 0 (multiplexer) up\n");
    if (rfcomm_sabm(cid, 2) != 0) {
        kprintf("bt: rfcomm: DLCI 2 SABM failed\n");
        l2_close(cid);
        return;
    }
    kprintf("bt: rfcomm: DLCI 2 (channel 1) up\n");
    const char *msg = "hello-bt";
    u16 ml = (u16)strlen(msg);
    if (rfcomm_send_uih(cid, 2, (const u8 *)msg, ml) != 0) {
        kprintf("bt: rfcomm: send failed\n");
        l2_close(cid);
        return;
    }
    u8 dlci = 0;
    u8 data[64];
    u16 got = 0;
    if (rfcomm_read_uih(cid, &dlci, data, (u16)sizeof(data), &got, 1500) != 0 ||
        dlci != 2 || got != ml || memcmp(data, msg, ml) != 0) {
        kprintf("bt: rfcomm: echo failed\n");
        l2_close(cid);
        return;
    }
    kprintf("bt: rfcomm: echoed \"%s\" (%u bytes)\n", msg, got);
    u8 disc[2];
    disc[0] = rfcomm_addr(2, 1);
    disc[1] = 0x53;
    l2_send(cid, disc, 2);
    l2_close(cid);
}

void bt_cmd_status(void)
{
    if (!g_up) {
        kprintf("bt: controller not initialised\n");
        return;
    }
    kprintf("bt: transport %s, state up\n", g_tr ? g_tr->name : "none");
    kprintf("bt: bd_addr %02x:%02x:%02x:%02x:%02x:%02x, HCI 0x%02x, LMP 0x%02x, "
            "manufacturer 0x%04x\n",
            g_bd_addr[5], g_bd_addr[4], g_bd_addr[3], g_bd_addr[2],
            g_bd_addr[1], g_bd_addr[0], g_hci_ver, g_lmp_ver, g_manufacturer);
    int open = 0;
    for (int i = 0; i < BT_L2_MAX; i++) {
        if (g_chans[i].used && g_chans[i].state == BT_L2_OPEN)
            open++;
    }
    kprintf("bt: l2cap: %d channel(s), %d open, max pdu %d\n", BT_L2_MAX, open,
            BT_L2_RX);
    kprintf("bt: services: Serial Port (0x1101) on RFCOMM channel 1, PSM "
            "0x0003\n");
}

void bt_init(void)
{
    u8 ret[32];
    u16 rlen = (u16)sizeof(ret);
    g_up = 0;
    evt_clear();
    g_tr = g_usb_transport ? g_usb_transport : &g_virt_transport;
    if (hci_cmd(BT_OP_RESET, 0, 0, ret, &rlen) != 0 || rlen < 1 ||
        ret[0] != 0) {
        kprintf("[ ok ] bt: controller reset failed\n");
        return;
    }
    u8 mask[8];
    memset(mask, 0, sizeof(mask));
    mask[0] = 0xFF;
    mask[1] = 0x3F;
    rlen = (u16)sizeof(ret);
    hci_cmd(BT_OP_SET_EVENT_MASK, mask, 8, ret, &rlen);
    rlen = (u16)sizeof(ret);
    if (hci_cmd(BT_OP_READ_LOCAL_VERSION, 0, 0, ret, &rlen) != 0 ||
        rlen < 9 || ret[0] != 0) {
        kprintf("[ ok ] bt: read local version failed\n");
        return;
    }
    g_hci_ver = ret[1];
    g_lmp_ver = ret[4];
    g_manufacturer = (u16)(ret[5] | (ret[6] << 8));
    rlen = (u16)sizeof(ret);
    if (hci_cmd(BT_OP_READ_BD_ADDR, 0, 0, ret, &rlen) != 0 || rlen < 7 ||
        ret[0] != 0) {
        kprintf("[ ok ] bt: read bd_addr failed\n");
        return;
    }
    memcpy(g_bd_addr, ret + 1, 6);
    g_up = 1;
    kprintf("[ ok ] bt: %s controller, BD_ADDR "
            "%02x:%02x:%02x:%02x:%02x:%02x, HCI 0x%02x, LMP 0x%02x, "
            "manufacturer 0x%04x\n",
            g_tr->name, g_bd_addr[5], g_bd_addr[4], g_bd_addr[3],
            g_bd_addr[2], g_bd_addr[1], g_bd_addr[0], g_hci_ver, g_lmp_ver,
            g_manufacturer);
}
