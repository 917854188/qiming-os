/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_NET_H
#define QK_NET_H

#include "types.h"

/*
 * Minimal IPv4 networking: PCI enumeration, an e1000 (82540EM) driver with
 * polled RX/TX rings, ARP, ICMP echo and a DHCP client. Everything runs from
 * the kernel shell (or any ring-0 context); there is no socket API yet.
 */
void net_init(void);
void net_status(void);
void net_dhcp(void);
void net_ping_cmd(const char *arg);

#endif /* QK_NET_H */
