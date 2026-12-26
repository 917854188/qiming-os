/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_NET_H
#define QK_NET_H

#include "types.h"

/*
 * Minimal IPv4 networking: PCI enumeration, an e1000 (82540EM) driver with
 * polled RX/TX rings, ARP, ICMP echo, a DHCP client and the packet hooks
 * used by the socket layer (kernel/sock.c).
 */
void net_init(void);
void net_status(void);
void net_dhcp(void);
void net_ping_cmd(const char *arg);

/* Socket-layer hooks (implemented in net.c). */
int net_ready(void);
u32 net_my_ip(void);
void net_poll(void);
int net_arp_resolve(u32 ip, u8 *mac, u32 timeout_ms);
int net_arp_lookup(u32 ip, u8 *mac);
int net_udp_send(u32 dst_ip, u16 sport, u16 dport, const u8 *data, u16 len);
int net_tcp_send(u32 dst_ip, u16 sport, u16 dport, u32 seq, u32 ack, u8 flags,
                 u16 window, const u8 *data, u16 len);

/* Implemented in sock.c, called from the IPv4 receive path. */
void sock_udp_input(u32 src_ip, u16 src_port, u16 dst_port, const u8 *data,
                    u16 len);
void sock_tcp_input(u32 src_ip, u16 src_port, u16 dst_port, u32 seq, u32 ack,
                    u8 flags, u16 window, const u8 *data, u16 len);

#endif /* QK_NET_H */
