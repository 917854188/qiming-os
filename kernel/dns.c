/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Host name resolution (M5 slice 5.2).
 *
 *  - IPv4 dotted quads and entries from /etc/hosts ("ADDRESS NAME [ALIAS]")
 *    are resolved without touching the network.
 *  - Other names are sent as a single A-record query over UDP to the DNS
 *    server learned from DHCP (net_dns_server()).  The query is retried a
 *    few times; the wait loop pumps the NIC with net_poll() and yields.
 *  - Exposed to user space through gethostbyname() (syscall 39) and to the
 *    kernel shell as `dns HOSTNAME`.
 */
#include "net.h"
#include "vfs.h"
#include "pit.h"
#include "sched.h"
#include "printf.h"
#include "string.h"
#include <qiming/syscall.h>

#define DNS_SERVER_PORT 53
#define DNS_LOCAL_BASE  41000
#define DNS_LOCAL_END   41999
#define DNS_RETRIES     3
#define DNS_TIMEOUT_MS  700

static u16 g_query_port;
static u16 g_query_id;
static u16 g_next_id = 0x5149;
static u16 g_next_port = DNS_LOCAL_BASE;
static int g_response; /* 0 pending, 1 answer, negative errno */
static u32 g_answer_ip;

/* Helpers shared with net.c (host-order IPv4 addresses, network-order wire). */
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

static int parse_ipv4(const char *s, u32 *out)
{
    u32 ip = 0;
    u32 cur = 0;
    int parts = 0;
    int digits = 0;
    for (; *s; s++) {
        if (*s == '.') {
            if (!digits || ++parts > 3)
                return -1;
            ip = (ip << 8) | cur;
            cur = 0;
            digits = 0;
        } else if (*s >= '0' && *s <= '9') {
            cur = cur * 10 + (u32)(*s - '0');
            if (cur > 255)
                return -1;
            digits++;
        } else {
            return -1;
        }
    }
    if (parts != 3 || !digits)
        return -1;
    *out = (ip << 8) | cur;
    return 0;
}

static void ip_str(u32 ip, char *out)
{
    int pos = 0;
    for (int i = 3; i >= 0; i--) {
        u32 part = (ip >> (i * 8)) & 0xFF;
        if (part >= 100) {
            out[pos++] = (char)('0' + part / 100);
            out[pos++] = (char)('0' + (part / 10) % 10);
            out[pos++] = (char)('0' + part % 10);
        } else if (part >= 10) {
            out[pos++] = (char)('0' + part / 10);
            out[pos++] = (char)('0' + part % 10);
        } else {
            out[pos++] = (char)('0' + part);
        }
        if (i > 0)
            out[pos++] = '.';
    }
    out[pos] = '\0';
}

/* ------------------------------------------------------------------ */
/* /etc/hosts                                                          */
/* ------------------------------------------------------------------ */

static int hosts_lookup(const char *name, u32 *ip_out)
{
    struct vfs_node *node = vfs_lookup("/etc/hosts");
    if (!node)
        return 0;
    u64 size = 0;
    const u8 *data = vfs_file_data(node, &size);
    if (!data || size == 0)
        return 0;
    u32 pos = 0;
    while (pos < size) {
        u32 line_end = pos;
        while (line_end < size && data[line_end] != '\n' && data[line_end] != '\r')
            line_end++;
        u32 p = pos;
        while (p < line_end && (data[p] == ' ' || data[p] == '\t'))
            p++;
        if (p < line_end && data[p] != '#') {
            char ipbuf[20];
            u32 n = 0;
            while (p < line_end && data[p] != ' ' && data[p] != '\t' &&
                   data[p] != '#' && n < sizeof(ipbuf) - 1)
                ipbuf[n++] = (char)data[p++];
            ipbuf[n] = '\0';
            u32 ip;
            if (parse_ipv4(ipbuf, &ip) == 0) {
                while (p < line_end) {
                    while (p < line_end && (data[p] == ' ' || data[p] == '\t'))
                        p++;
                    if (p >= line_end || data[p] == '#')
                        break;
                    u32 ts = p;
                    while (p < line_end && data[p] != ' ' && data[p] != '\t' &&
                           data[p] != '#')
                        p++;
                    u32 tl = p - ts;
                    if (tl == strlen(name)) {
                        u32 i = 0;
                        while (i < tl && (char)data[ts + i] == name[i])
                            i++;
                        if (i == tl) {
                            *ip_out = ip;
                            return 1;
                        }
                    }
                }
            }
        }
        pos = line_end;
        while (pos < size && (data[pos] == '\n' || data[pos] == '\r'))
            pos++;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* DNS wire format                                                     */
/* ------------------------------------------------------------------ */

static int encode_name(const char *name, u8 *out, u16 *outlen)
{
    size_t len = strlen(name);
    if (len == 0 || len > 253)
        return -1;
    if (name[len - 1] == '.')
        len--;
    if (len == 0)
        return -1;
    u16 pos = 0;
    size_t i = 0;
    while (i < len) {
        size_t start = i;
        while (i < len && name[i] != '.') {
            if (name[i] == ' ' || name[i] == '\t' || name[i] == '\r' ||
                name[i] == '\n')
                return -1;
            i++;
        }
        size_t l = i - start;
        if (l == 0 || l > 63)
            return -1;
        if ((u32)pos + 1 + l >= 254)
            return -1;
        out[pos++] = (u8)l;
        memcpy(out + pos, name + start, l);
        pos = (u16)(pos + l);
        if (i < len)
            i++; /* skip the dot */
    }
    out[pos++] = 0;
    *outlen = pos;
    return 0;
}

static int skip_name(const u8 *d, u16 len, u16 *off)
{
    u16 pos = *off;
    int guard = 0;
    while (pos < len) {
        u8 c = d[pos];
        if (c == 0) {
            *off = (u16)(pos + 1);
            return 0;
        }
        if ((c & 0xC0) == 0xC0) {
            if (pos + 1 >= len)
                return -1;
            *off = (u16)(pos + 2);
            return 0;
        }
        if (c & 0xC0)
            return -1;
        pos = (u16)(pos + 1 + c);
        if (++guard > 64)
            return -1;
    }
    return -1;
}

static void dns_handle(const u8 *d, u16 len)
{
    if (len < 12 || rd16(d) != g_query_id)
        return;
    u16 flags = rd16(d + 2);
    if (!(flags & 0x8000)) /* not a response */
        return;
    if ((flags & 0x000F) != 0) { /* NXDOMAIN or another error RCODE */
        g_response = -QK_ENOENT;
        return;
    }
    u16 ancount = rd16(d + 6);
    if (ancount == 0) {
        g_response = -QK_ENOENT;
        return;
    }
    u16 off = 12;
    u16 qdcount = rd16(d + 4);
    for (u16 i = 0; i < qdcount; i++) {
        if (skip_name(d, len, &off) != 0)
            return;
        if ((u32)off + 4 > len)
            return;
        off = (u16)(off + 4);
    }
    for (u16 i = 0; i < ancount; i++) {
        if (skip_name(d, len, &off) != 0)
            return;
        if ((u32)off + 10 > len)
            return;
        u16 type = rd16(d + off);
        u16 cls = rd16(d + off + 2);
        u16 rdlen = rd16(d + off + 8);
        off = (u16)(off + 10);
        if ((u32)off + rdlen > len)
            return;
        if (type == 1 && cls == 1 && rdlen == 4) {
            g_answer_ip = rd32(d + off);
            g_response = 1;
            return;
        }
        off = (u16)(off + rdlen);
    }
    g_response = -QK_ENOENT;
}

/* Called from net.c's UDP receive path.  Returns 1 when the datagram was
 * consumed by the resolver. */
int dns_udp_input(u16 src_port, u16 dst_port, const u8 *data, u16 len)
{
    if (!g_query_port || dst_port != g_query_port)
        return 0;
    if (src_port == DNS_SERVER_PORT)
        dns_handle(data, len);
    return 1;
}

static int dns_query(const char *name, u32 server, u8 *query, u16 *qlen_out)
{
    memset(query, 0, 512);
    g_query_id = g_next_id++;
    u16 qname_len = 0;
    if (encode_name(name, query + 12, &qname_len) != 0)
        return -1;
    wr16(query + 0, g_query_id);
    wr16(query + 2, 0x0100); /* RD: recursion desired */
    wr16(query + 4, 1);      /* QDCOUNT */
    u16 pos = (u16)(12 + qname_len);
    wr16(query + pos, 1); /* QTYPE A */
    pos = (u16)(pos + 2);
    wr16(query + pos, 1); /* QCLASS IN */
    pos = (u16)(pos + 2);
    *qlen_out = pos;
    (void)server;
    return 0;
}

int net_dns_resolve(const char *name, u32 *ip_out)
{
    if (!name || !*name || !ip_out)
        return -QK_EINVAL;
    u32 ip;
    if (parse_ipv4(name, &ip) == 0) {
        *ip_out = ip;
        return 0;
    }
    if (hosts_lookup(name, &ip)) {
        *ip_out = ip;
        return 0;
    }
    if (!net_ready())
        return -QK_ENETUNREACH;
    if (net_my_ip() == 0 || net_dns_server() == 0)
        return -QK_ENETUNREACH;
    u32 server = net_dns_server();
    u8 query[512];
    u16 qlen = 0;
    if (dns_query(name, server, query, &qlen) != 0)
        return -QK_EINVAL;
    u8 mac[6];
    u32 hop = net_next_hop(server);
    if (!hop || net_arp_resolve(hop, mac, 500) != 0)
        return -QK_EHOSTUNREACH;
    u16 local_port = g_next_port++;
    if (g_next_port > DNS_LOCAL_END)
        g_next_port = DNS_LOCAL_BASE;
    int result = -QK_ETIMEDOUT;
    for (int attempt = 0; attempt < DNS_RETRIES; attempt++) {
        g_response = 0;
        g_query_port = local_port;
        if (net_udp_send(server, local_port, DNS_SERVER_PORT, query, qlen) != 0) {
            g_query_port = 0;
            return -QK_EIO;
        }
        u64 deadline = pit_uptime_ms() + DNS_TIMEOUT_MS;
        while (pit_uptime_ms() < deadline) {
            net_poll();
            if (g_response != 0)
                break;
            sched_sleep_ticks(1);
        }
        if (g_response == 1) {
            *ip_out = g_answer_ip;
            result = 0;
            break;
        }
        if (g_response < 0) {
            result = g_response;
            break;
        }
        result = -QK_ETIMEDOUT;
    }
    g_query_port = 0;
    return result;
}

void net_dns_cmd(const char *arg)
{
    while (*arg == ' ' || *arg == '\t')
        arg++;
    if (!*arg) {
        kprintf("dns: usage: dns HOSTNAME\n");
        return;
    }
    char name[256];
    int n = 0;
    while (arg[n] && arg[n] != ' ' && arg[n] != '\t' &&
           n < (int)sizeof(name) - 1) {
        name[n] = arg[n];
        n++;
    }
    name[n] = '\0';
    u32 ip = 0;
    int r = net_dns_resolve(name, &ip);
    if (r == 0) {
        char s[16];
        ip_str(ip, s);
        kprintf("dns: %s -> %s\n", name, s);
    } else if (r == -QK_ENETUNREACH) {
        if (!net_ready())
            kprintf("dns: no network device\n");
        else
            kprintf("dns: no IP address configured (run dhcp first)\n");
    } else if (r == -QK_ENOENT) {
        kprintf("dns: %s: host not found\n", name);
    } else if (r == -QK_ETIMEDOUT) {
        kprintf("dns: %s: lookup timed out\n", name);
    } else if (r == -QK_EHOSTUNREACH) {
        kprintf("dns: %s: no ARP reply\n", name);
    } else if (r == -QK_EINVAL) {
        kprintf("dns: %s: invalid host name\n", name);
    } else {
        kprintf("dns: %s: lookup failed (%d)\n", name, r);
    }
}
