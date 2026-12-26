/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_NET_H
#define QK_NET_H

#include "types.h"

/*
 * Minimal IPv4 networking: PCI enumeration, e1000/e1000e, RTL8139 or
 * virtio-net drivers with polled RX/TX rings, ARP, ICMP echo, a DHCP client
 * and the packet hooks
 * used by the socket layer (kernel/sock.c).
 */
void net_init(void);
void net_status(void);
void net_dhcp(void);
void net_ping_cmd(const char *arg);
void net_dns_cmd(const char *arg);

/* Host name resolution (implemented in dns.c): dotted quad, /etc/hosts or
 * a UDP A-record query to the DHCP-provided DNS server.  Returns 0 and
 * stores the host-order IPv4 address, or a negative errno. */
int net_dns_resolve(const char *name, u32 *ip_out);

/* Socket-layer hooks (implemented in net.c). */
int net_ready(void);
u32 net_my_ip(void);
u32 net_dns_server(void);
u32 net_next_hop(u32 dst_ip);
void net_poll(void);
int net_arp_resolve(u32 ip, u8 *mac, u32 timeout_ms);
int net_arp_lookup(u32 ip, u8 *mac);
int net_udp_send(u32 dst_ip, u16 sport, u16 dport, const u8 *data, u16 len);
int net_tcp_send(u32 dst_ip, u16 sport, u16 dport, u32 seq, u32 ack, u8 flags,
                 u16 window, const u8 *data, u16 len);

/* Implemented in dns.c, called from the IPv4 UDP receive path. */
int dns_udp_input(u16 src_port, u16 dst_port, const u8 *data, u16 len);

/* Implemented in sock.c, called from the IPv4 receive path. */
void sock_udp_input(u32 src_ip, u16 src_port, u16 dst_port, const u8 *data,
                    u16 len);
void sock_tcp_input(u32 src_ip, u16 src_port, u16 dst_port, u32 seq, u32 ack,
                    u8 flags, u16 window, const u8 *data, u16 len);

#endif /* QK_NET_H */
