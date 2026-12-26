/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Minimal socket layer for QimingOS (M5 slice 5.1).
 *
 *  - AF_INET only, SOCK_DGRAM (UDP) and SOCK_STREAM (a client-side TCP
 *    subset: active open, stop-and-wait send, in-order receive with FIN/EOF).
 *  - UDP sockets have a small queue of received datagrams.  A socket that
 *    is not bound is given an ephemeral port (49152 and up) on first use.
 *  - TCP sockets advertise a fixed receive window (SOCK_RX_CAP bytes), send
 *    at most TCP_MSS bytes per segment and retransmit unacknowledged
 *    segments.  The sender waits for each ACK before sending the next
 *    segment, which is slow over a real network but simple and reliable.
 *  - Every socket owns buffers inside the static table, so allocation can
 *    only fail when all SOCK_MAX slots are in use (-ENFILE).
 */
#include "sock.h"
#include "proc.h"
#include "net.h"
#include "pit.h"
#include "sched.h"
#include "string.h"
#include <qiming/syscall.h>

#define SOCK_MAX        16
#define SOCK_RX_CAP     8192
#define SOCK_UDP_QUEUE  4
#define SOCK_UDP_MAX    1500
#define TCP_MSS         1400

#define TCP_FIN 0x01
#define TCP_SYN 0x02
#define TCP_RST 0x04
#define TCP_PSH 0x08
#define TCP_ACK 0x10

#define TCP_CLOSED      0
#define TCP_SYN_SENT    1
#define TCP_ESTABLISHED 2
#define TCP_CLOSE_WAIT  3
#define TCP_ERROR       4
#define TCP_LISTEN      5

struct sock_udp_pkt {
    u16 len;
    u16 src_port;
    u32 src_ip;
    u8 data[SOCK_UDP_MAX];
};

struct qk_sock {
    int used;
    int type; /* QK_SOCK_STREAM or QK_SOCK_DGRAM */
    int bound;
    int connected;
    u32 refs;

    u16 local_port;
    u32 local_ip;
    u16 remote_port;
    u32 remote_ip;

    /* UDP receive queue (circular, up to SOCK_UDP_QUEUE datagrams). */
    u8 uq_head;
    u8 uq_tail;
    u8 uq_count;
    struct sock_udp_pkt uq[SOCK_UDP_QUEUE];

    /* TCP state. */
    int tcp_state;
    int tcp_error; /* negative errno or 0 */
    int eof;
    u32 snd_una;
    u32 snd_nxt;
    u32 rcv_nxt;
    u16 peer_window;
    u32 rxlen;
    u8 rxbuf[SOCK_RX_CAP];

    /* Passive open (listen/accept): children of a listening socket. */
    int accepted_pending;
    int backlog;
    struct qk_sock *parent;
};

static struct qk_sock g_socks[SOCK_MAX];
static u16 g_next_port = 49152;

/* Convert between host order and the network-order fields of
 * struct qk_sockaddr_in stored in memory. */
static u16 swap16(u16 v)
{
    return (u16)((v >> 8) | (v << 8));
}

static u32 swap32(u32 v)
{
    return __builtin_bswap32(v);
}

static int read_sockaddr(u64 uaddr, u64 alen, u32 *ip, u16 *port)
{
    struct qk_sockaddr_in a;
    if (!uaddr || alen < sizeof(a))
        return -QK_EINVAL;
    if (copy_from_user(&a, uaddr, sizeof(a)) != 0)
        return -QK_EFAULT;
    if (a.sin_family != QK_AF_INET)
        return -QK_EAFNOSUPPORT;
    *port = swap16(a.sin_port);
    *ip = swap32(a.sin_addr);
    return 0;
}

static int write_sockaddr(u64 uaddr, u64 alen, u32 ip, u16 port)
{
    struct qk_sockaddr_in a;
    if (!uaddr)
        return 0;
    if (alen < sizeof(a))
        return -QK_EINVAL;
    memset(&a, 0, sizeof(a));
    a.sin_family = QK_AF_INET;
    a.sin_port = swap16(port);
    a.sin_addr = swap32(ip);
    if (copy_to_user(uaddr, &a, sizeof(a)) != 0)
        return -QK_EFAULT;
    return 0;
}

static struct qk_sock *fd_sock(u64 fd)
{
    struct qk_file *f = proc_fd_get((int)fd);
    if (!f || !f->sock)
        return NULL;
    return f->sock;
}

static u16 alloc_port(struct qk_sock *self)
{
    for (int tries = 0; tries < 2000; tries++) {
        u16 p = g_next_port;
        g_next_port = (g_next_port >= 65000) ? 49152 : (u16)(g_next_port + 1);
        int taken = 0;
        for (int i = 0; i < SOCK_MAX; i++) {
            struct qk_sock *o = &g_socks[i];
            if (o == self || !o->used || !o->bound)
                continue;
            if (o->local_port == p) {
                taken = 1;
                break;
            }
        }
        if (!taken)
            return p;
    }
    return 0;
}

static int autobind(struct qk_sock *s)
{
    if (s->bound)
        return 0;
    u16 p = alloc_port(s);
    if (!p)
        return -QK_EADDRINUSE;
    s->local_port = p;
    s->local_ip = 0;
    s->bound = 1;
    return 0;
}

struct qk_sock *sock_alloc(int type)
{
    for (int i = 0; i < SOCK_MAX; i++) {
        if (!g_socks[i].used) {
            memset(&g_socks[i], 0, sizeof(g_socks[i]));
            g_socks[i].used = 1;
            g_socks[i].type = type;
            g_socks[i].refs = 1;
            return &g_socks[i];
        }
    }
    return NULL;
}

void sock_retain(struct qk_sock *s)
{
    if (s && s->used)
        s->refs++;
}

void sock_release(struct qk_sock *s)
{
    if (!s || !s->used)
        return;
    if (s->refs > 1) {
        s->refs--;
        return;
    }
    if (s->type == QK_SOCK_STREAM &&
        (s->tcp_state == TCP_ESTABLISHED || s->tcp_state == TCP_CLOSE_WAIT)) {
        u8 mac[6];
        if (net_arp_lookup(s->remote_ip, mac))
            net_tcp_send(s->remote_ip, s->local_port, s->remote_port,
                         s->snd_nxt, s->rcv_nxt, TCP_FIN | TCP_ACK, 0, NULL, 0);
    }
    /* Drop unaccepted children of a listening socket and detach any
     * already-accepted children so they keep working independently. */
    for (int i = 0; i < SOCK_MAX; i++) {
        struct qk_sock *c = &g_socks[i];
        if (!c->used || c->parent != s)
            continue;
        if (c->accepted_pending)
            c->used = 0;
        c->parent = NULL;
    }
    s->used = 0;
}

u32 sock_pending(const struct qk_sock *s)
{
    if (!s || !s->used)
        return 0;
    if (s->type == QK_SOCK_DGRAM) {
        u32 total = 0;
        for (u8 i = 0; i < s->uq_count; i++) {
            u32 idx = (u32)(s->uq_head + i) % SOCK_UDP_QUEUE;
            total += s->uq[idx].len;
        }
        return total;
    }
    return s->rxlen;
}

/* ------------------------------------------------------------------ */
/* TCP                                                                 */
/* ------------------------------------------------------------------ */

static int tcp_emit(struct qk_sock *s, u8 flags, u32 seq, const u8 *data,
                    u16 len)
{
    u16 win = (s->rxlen < SOCK_RX_CAP) ? (u16)(SOCK_RX_CAP - s->rxlen) : 0;
    return net_tcp_send(s->remote_ip, s->local_port, s->remote_port, seq,
                        s->rcv_nxt, flags, win, data, len);
}

void sock_tcp_input(u32 src_ip, u16 src_port, u16 dst_port, u32 seq, u32 ack,
                    u8 flags, u16 window, const u8 *data, u16 len)
{
    struct qk_sock *s = NULL;
    for (int i = 0; i < SOCK_MAX; i++) {
        struct qk_sock *c = &g_socks[i];
        if (!c->used || c->type != QK_SOCK_STREAM || !c->bound)
            continue;
        if (c->local_port != dst_port)
            continue;
        if (c->remote_ip == src_ip && c->remote_port == src_port) {
            s = c;
            break;
        }
    }
    if (!s) {
        /* Passive open: a SYN for a listening socket creates a child
         * connection that accept() hands out as a fresh file descriptor. */
        if ((flags & TCP_SYN) && !(flags & TCP_ACK)) {
            for (int i = 0; i < SOCK_MAX; i++) {
                struct qk_sock *l = &g_socks[i];
                if (!l->used || l->type != QK_SOCK_STREAM || !l->bound ||
                    l->tcp_state != TCP_LISTEN || l->local_port != dst_port)
                    continue;
                if (l->local_ip && l->local_ip != net_my_ip())
                    continue;
                int pending = 0;
                for (int j = 0; j < SOCK_MAX; j++) {
                    if (g_socks[j].used && g_socks[j].parent == l &&
                        g_socks[j].accepted_pending)
                        pending++;
                }
                if (pending >= l->backlog)
                    return;
                struct qk_sock *c = sock_alloc(QK_SOCK_STREAM);
                if (!c)
                    return;
                u32 base = 0x30000000u +
                           (u32)(pit_uptime_ms() & 0xFFFFu) * 131u;
                c->bound = 1;
                c->local_ip = net_my_ip();
                c->local_port = dst_port;
                c->remote_ip = src_ip;
                c->remote_port = src_port;
                c->snd_una = base;
                c->snd_nxt = base + 1;
                c->rcv_nxt = seq + 1;
                c->peer_window = window;
                c->tcp_state = TCP_ESTABLISHED;
                c->connected = 1;
                c->parent = l;
                c->accepted_pending = 1;
                (void)net_tcp_send(src_ip, dst_port, src_port, c->snd_una,
                                   c->rcv_nxt, TCP_SYN | TCP_ACK,
                                   SOCK_RX_CAP, NULL, 0);
            }
        }
        return;
    }

    if (flags & TCP_RST) {
        s->tcp_error = (s->tcp_state == TCP_SYN_SENT) ? -QK_ECONNREFUSED
                                                     : -QK_ECONNRESET;
        s->tcp_state = TCP_ERROR;
        s->eof = 1;
        return;
    }

    if (s->tcp_state == TCP_SYN_SENT) {
        if ((flags & (TCP_SYN | TCP_ACK)) == (TCP_SYN | TCP_ACK) &&
            ack == s->snd_nxt) {
            s->snd_una = ack;
            s->rcv_nxt = seq + 1;
            s->peer_window = window;
            s->tcp_state = TCP_ESTABLISHED;
            s->connected = 1;
            tcp_emit(s, TCP_ACK, s->snd_nxt, NULL, 0);
        }
        return;
    }

    if (s->tcp_state != TCP_ESTABLISHED && s->tcp_state != TCP_CLOSE_WAIT)
        return;

    s->peer_window = window;
    if ((flags & TCP_ACK) && ack != 0) {
        if ((i32)(ack - s->snd_una) > 0 && (i32)(ack - s->snd_nxt) <= 0)
            s->snd_una = ack;
    }

    int need_ack = 0;
    if (len > 0) {
        if (seq == s->rcv_nxt) {
            u16 off = 0;
            while (off < len && s->rxlen < SOCK_RX_CAP)
                s->rxbuf[s->rxlen++] = data[off++];
            s->rcv_nxt += off;
            need_ack = 1;
        } else {
            /* Duplicate old data or a gap: re-ACK what we already have. */
            need_ack = 1;
        }
    }
    if (flags & TCP_FIN) {
        if (seq + len == s->rcv_nxt) {
            s->rcv_nxt++;
            s->tcp_state = TCP_CLOSE_WAIT;
            s->eof = 1;
            need_ack = 1;
        }
    }
    if (need_ack)
        tcp_emit(s, TCP_ACK, s->snd_nxt, NULL, 0);
}

static i64 sock_stream_read(struct qk_sock *s, u64 ubuf, u64 len)
{
    u64 deadline;
    if (len == 0)
        return 0;
    if (s->tcp_state == TCP_CLOSED || s->tcp_state == TCP_LISTEN)
        return -QK_ENOTCONN;
    deadline = pit_uptime_ms() + 8000;
    for (;;) {
        if (s->rxlen > 0) {
            u64 n = MIN(len, (u64)s->rxlen);
            if (copy_to_user(ubuf, s->rxbuf, (size_t)n) != 0)
                return -QK_EFAULT;
            if (n < s->rxlen)
                memmove(s->rxbuf, s->rxbuf + n, (size_t)(s->rxlen - n));
            s->rxlen -= (u32)n;
            return (i64)n;
        }
        if (s->tcp_error)
            return s->tcp_error;
        if (s->eof)
            return 0;
        net_poll();
        if (s->rxlen > 0 || s->tcp_error || s->eof)
            continue;
        if (s->tcp_state == TCP_ESTABLISHED || s->tcp_state == TCP_CLOSE_WAIT ||
            s->tcp_state == TCP_SYN_SENT) {
            if (pit_uptime_ms() >= deadline)
                return -QK_ETIMEDOUT;
            sched_sleep_ticks(1);
        } else if (s->tcp_state == TCP_CLOSED) {
            return -QK_ENOTCONN;
        } else {
            return s->tcp_error ? s->tcp_error : -QK_ECONNRESET;
        }
    }
}

static i64 sock_stream_write(struct qk_sock *s, u64 ubuf, u64 len)
{
    u64 done = 0;
    if (len == 0)
        return 0;
    if (s->tcp_state == TCP_ERROR)
        return s->tcp_error ? s->tcp_error : -QK_EPIPE;
    if (s->tcp_state != TCP_ESTABLISHED && s->tcp_state != TCP_CLOSE_WAIT)
        return -QK_ENOTCONN;

    while (done < len) {
        u8 kbuf[TCP_MSS];
        u16 chunk = (u16)MIN((u64)TCP_MSS, len - done);
        u32 seq;
        int acked = 0;

        if (s->tcp_state == TCP_ERROR)
            return done ? (i64)done : (s->tcp_error ? s->tcp_error : -QK_EPIPE);
        if (copy_from_user(kbuf, ubuf + done, chunk) != 0)
            return done ? (i64)done : -QK_EFAULT;

        seq = s->snd_nxt;
        s->snd_nxt += chunk;
        for (int attempt = 0; attempt < 4 && !acked; attempt++) {
            u64 deadline;
            (void)tcp_emit(s, TCP_PSH | TCP_ACK, seq, kbuf, chunk);
            deadline = pit_uptime_ms() + 500;
            for (;;) {
                if (s->tcp_error)
                    break;
                if ((i32)(s->snd_una - s->snd_nxt) >= 0) {
                    acked = 1;
                    break;
                }
                if (pit_uptime_ms() >= deadline)
                    break;
                net_poll();
                if (s->tcp_error || (i32)(s->snd_una - s->snd_nxt) >= 0)
                    continue;
                sched_sleep_ticks(1);
            }
        }
        if (s->tcp_error)
            return done ? (i64)done : s->tcp_error;
        if (!acked) {
            s->tcp_state = TCP_ERROR;
            s->tcp_error = -QK_ETIMEDOUT;
            return done ? (i64)done : -QK_ETIMEDOUT;
        }
        done += chunk;
    }
    return (i64)done;
}

/* ------------------------------------------------------------------ */
/* UDP                                                                 */
/* ------------------------------------------------------------------ */

void sock_udp_input(u32 src_ip, u16 src_port, u16 dst_port, const u8 *data,
                    u16 len)
{
    for (int i = 0; i < SOCK_MAX; i++) {
        struct qk_sock *s = &g_socks[i];
        if (!s->used || s->type != QK_SOCK_DGRAM || !s->bound)
            continue;
        if (s->local_port != dst_port)
            continue;
        if (s->connected &&
            (s->remote_ip != src_ip || s->remote_port != src_port))
            continue;
        if (s->uq_count >= SOCK_UDP_QUEUE)
            continue;
        struct sock_udp_pkt *p = &s->uq[s->uq_tail];
        p->len = MIN(len, (u16)SOCK_UDP_MAX);
        p->src_ip = src_ip;
        p->src_port = src_port;
        memcpy(p->data, data, p->len);
        s->uq_tail = (u8)((s->uq_tail + 1) % SOCK_UDP_QUEUE);
        s->uq_count++;
    }
}

static i64 sock_udp_recv(struct qk_sock *s, u64 ubuf, u64 len, u64 uaddr,
                         u64 ualen)
{
    u64 deadline = pit_uptime_ms() + 5000;
    for (;;) {
        if (s->uq_count > 0) {
            struct sock_udp_pkt *p = &s->uq[s->uq_head];
            u64 n = MIN(len, (u64)p->len);
            int wr;
            if (n > 0 && copy_to_user(ubuf, p->data, (size_t)n) != 0)
                return -QK_EFAULT;
            wr = write_sockaddr(uaddr, ualen, p->src_ip, p->src_port);
            if (wr != 0)
                return wr;
            s->uq_head = (u8)((s->uq_head + 1) % SOCK_UDP_QUEUE);
            s->uq_count--;
            return (i64)n;
        }
        net_poll();
        if (s->uq_count > 0)
            continue;
        if (pit_uptime_ms() >= deadline)
            return -QK_ETIMEDOUT;
        sched_sleep_ticks(1);
    }
}

static i64 sock_udp_send(struct qk_sock *s, const u8 *kbuf, u16 len, u32 dst_ip,
                         u16 dst_port)
{
    u8 mac[6];
    if (len > 1472)
        return -QK_EINVAL;
    if (!net_arp_lookup(dst_ip, mac)) {
        if (net_arp_resolve(dst_ip, mac, 1000) != 0)
            return -QK_EHOSTUNREACH;
    }
    if (net_udp_send(dst_ip, s->local_port, dst_port, kbuf, len) != 0)
        return -QK_EIO;
    return (i64)len;
}

/* ------------------------------------------------------------------ */
/* read()/write() and system calls                                     */
/* ------------------------------------------------------------------ */

i64 sock_read_user(struct qk_sock *s, u64 ubuf, u64 len)
{
    if (len == 0)
        return 0;
    if (s->type == QK_SOCK_DGRAM)
        return sock_udp_recv(s, ubuf, len, 0, 0);
    return sock_stream_read(s, ubuf, len);
}

i64 sock_write_user(struct qk_sock *s, u64 ubuf, u64 len)
{
    if (len == 0)
        return 0;
    if (s->type == QK_SOCK_DGRAM) {
        u8 kbuf[1472];
        int r;
        if (!s->connected)
            return -QK_ENOTCONN;
        if (len > sizeof(kbuf))
            return -QK_EINVAL;
        r = autobind(s);
        if (r != 0)
            return r;
        if (copy_from_user(kbuf, ubuf, (size_t)len) != 0)
            return -QK_EFAULT;
        return sock_udp_send(s, kbuf, (u16)len, s->remote_ip, s->remote_port);
    }
    return sock_stream_write(s, ubuf, len);
}

i64 sock_sys_socket(u64 domain, u64 type, u64 proto)
{
    struct qk_sock *s;
    int fd;
    if (domain != QK_AF_INET)
        return -QK_EAFNOSUPPORT;
    if (type != QK_SOCK_STREAM && type != QK_SOCK_DGRAM)
        return -QK_EINVAL;
    if (proto != 0)
        return -QK_EINVAL;
    s = sock_alloc((int)type);
    if (!s)
        return -QK_ENFILE;
    fd = proc_fd_alloc_sock(s, QK_O_RDWR);
    if (fd < 0) {
        s->used = 0;
        return fd;
    }
    return fd;
}

i64 sock_sys_bind(u64 fd, u64 uaddr, u64 alen)
{
    struct qk_sock *s = fd_sock(fd);
    u32 ip;
    u16 port;
    int r;
    if (!s)
        return -QK_ENOTSOCK;
    if (s->bound)
        return -QK_EINVAL;
    r = read_sockaddr(uaddr, alen, &ip, &port);
    if (r != 0)
        return r;
    if (port == 0) {
        port = alloc_port(s);
        if (!port)
            return -QK_EADDRINUSE;
    } else {
        for (int i = 0; i < SOCK_MAX; i++) {
            struct qk_sock *o = &g_socks[i];
            if (o->used && o != s && o->bound && o->local_port == port)
                return -QK_EADDRINUSE;
        }
    }
    s->local_port = port;
    s->local_ip = ip;
    s->bound = 1;
    return 0;
}

i64 sock_sys_connect(u64 fd, u64 uaddr, u64 alen)
{
    struct qk_sock *s = fd_sock(fd);
    u32 ip;
    u16 port;
    int r;
    if (!s)
        return -QK_ENOTSOCK;

    r = read_sockaddr(uaddr, alen, &ip, &port);
    if (r != 0)
        return r;
    if (port == 0 || ip == 0)
        return -QK_EINVAL;

    if (s->type == QK_SOCK_DGRAM) {
        r = autobind(s);
        if (r != 0)
            return r;
        s->remote_ip = ip;
        s->remote_port = port;
        s->connected = 1;
        return 0;
    }

    if (s->tcp_state == TCP_ESTABLISHED || s->tcp_state == TCP_CLOSE_WAIT)
        return -QK_EISCONN;
    if (s->tcp_state == TCP_SYN_SENT)
        return -QK_EINVAL;
    r = autobind(s);
    if (r != 0)
        return r;
    if (!net_ready() || net_my_ip() == 0)
        return -QK_ENETUNREACH;
    {
        u8 mac[6];
        if (net_arp_resolve(ip, mac, 1000) != 0)
            return -QK_EHOSTUNREACH;
    }

    s->remote_ip = ip;
    s->remote_port = port;
    s->local_ip = net_my_ip();
    s->snd_una = 0x20000000u + (u32)(pit_uptime_ms() & 0xFFFF) * 131u;
    s->snd_nxt = s->snd_una + 1;
    s->rcv_nxt = 0;
    s->tcp_error = 0;
    s->eof = 0;
    s->tcp_state = TCP_SYN_SENT;

    for (int attempt = 0; attempt < 4; attempt++) {
        u64 deadline;
        (void)tcp_emit(s, TCP_SYN, s->snd_una, NULL, 0);
        deadline = pit_uptime_ms() + 500;
        while (s->tcp_state == TCP_SYN_SENT) {
            if (pit_uptime_ms() >= deadline)
                break;
            net_poll();
            if (s->tcp_state != TCP_SYN_SENT)
                break;
            sched_sleep_ticks(1);
        }
        if (s->tcp_state == TCP_ESTABLISHED) {
            s->connected = 1;
            return 0;
        }
        if (s->tcp_state == TCP_ERROR) {
            return s->tcp_error ? s->tcp_error : -QK_ECONNREFUSED;
        }
    }
    s->tcp_state = TCP_ERROR;
    s->tcp_error = -QK_ETIMEDOUT;
    return -QK_ETIMEDOUT;
}

i64 sock_sys_sendto(u64 fd, u64 ubuf, u64 len, u64 flags, u64 uaddr, u64 alen)
{
    struct qk_sock *s;
    if (flags != 0)
        return -QK_EINVAL;
    s = fd_sock(fd);
    if (!s)
        return -QK_ENOTSOCK;
    if (s->type == QK_SOCK_STREAM)
        return sock_stream_write(s, ubuf, len);

    u32 dst_ip;
    u16 dst_port;
    if (uaddr) {
        int r = read_sockaddr(uaddr, alen, &dst_ip, &dst_port);
        if (r != 0)
            return r;
        if (dst_port == 0)
            return -QK_EINVAL;
    } else if (s->connected) {
        dst_ip = s->remote_ip;
        dst_port = s->remote_port;
    } else {
        return -QK_ENOTCONN;
    }
    if (len > 1472)
        return -QK_EINVAL;
    {
        int r = autobind(s);
        if (r != 0)
            return r;
    }
    {
        u8 kbuf[1472];
        if (len > 0 && copy_from_user(kbuf, ubuf, (size_t)len) != 0)
            return -QK_EFAULT;
        return sock_udp_send(s, kbuf, (u16)len, dst_ip, dst_port);
    }
}

i64 sock_sys_recvfrom(u64 fd, u64 ubuf, u64 len, u64 flags, u64 uaddr,
                      u64 ualen)
{
    struct qk_sock *s;
    if (flags != 0)
        return -QK_EINVAL;
    s = fd_sock(fd);
    if (!s)
        return -QK_ENOTSOCK;
    if (s->type == QK_SOCK_DGRAM)
        return sock_udp_recv(s, ubuf, len, uaddr, ualen);

    i64 n = sock_stream_read(s, ubuf, len);
    if (n >= 0 && uaddr) {
        int wr = write_sockaddr(uaddr, ualen, s->remote_ip, s->remote_port);
        if (wr != 0)
            return wr;
    }
    return n;
}

i64 sock_sys_listen(u64 fd, u64 backlog)
{
    struct qk_sock *s = fd_sock(fd);
    int r;
    if (!s)
        return -QK_ENOTSOCK;
    if (s->type != QK_SOCK_STREAM)
        return -QK_EINVAL;
    if (s->tcp_state != TCP_CLOSED)
        return -QK_EINVAL;
    r = autobind(s);
    if (r != 0)
        return r;
    if (backlog < 1)
        backlog = 1;
    if (backlog > 8)
        backlog = 8;
    s->backlog = (int)backlog;
    s->tcp_state = TCP_LISTEN;
    return 0;
}

i64 sock_sys_accept(u64 fd, u64 uaddr, u64 ualen)
{
    struct qk_sock *s = fd_sock(fd);
    u64 deadline;
    if (!s)
        return -QK_ENOTSOCK;
    if (s->tcp_state != TCP_LISTEN)
        return -QK_EINVAL;
    deadline = pit_uptime_ms() + 15000;
    for (;;) {
        for (int i = 0; i < SOCK_MAX; i++) {
            struct qk_sock *c = &g_socks[i];
            int wr;
            int nfd;
            if (!c->used || c->parent != s || !c->accepted_pending)
                continue;
            wr = write_sockaddr(uaddr, ualen, c->remote_ip, c->remote_port);
            if (wr != 0)
                return wr;
            c->accepted_pending = 0;
            c->parent = NULL;
            nfd = proc_fd_alloc_sock(c, QK_O_RDWR);
            if (nfd < 0) {
                sock_release(c);
                return nfd;
            }
            return nfd;
        }
        net_poll();
        {
            int have = 0;
            for (int i = 0; i < SOCK_MAX; i++) {
                if (g_socks[i].used && g_socks[i].parent == s &&
                    g_socks[i].accepted_pending) {
                    have = 1;
                    break;
                }
            }
            if (!have) {
                if (pit_uptime_ms() >= deadline)
                    return -QK_ETIMEDOUT;
                sched_sleep_ticks(1);
            }
        }
    }
}
