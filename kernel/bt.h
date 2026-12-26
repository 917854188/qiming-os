/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_BT_H
#define QK_BT_H

#include "types.h"

/*
 * Bluetooth host stack: HCI command/event handling, L2CAP signaling and
 * data channels, an SDP client/server pair and a minimal RFCOMM client.
 * A built-in virtual HCI controller with a simulated peer device makes the
 * stack testable without Bluetooth hardware; a USB HCI transport
 * (class E0/01/01) can be registered by the USB driver.
 */
struct bt_transport {
    const char *name;
    int (*send)(const u8 *pkt, u16 len); /* full HCI packet including type */
    int (*pump)(void);                   /* poll the transport for input */
};

void bt_register_transport(const struct bt_transport *t);
void bt_rx_hci(const u8 *pkt, u16 len);
void bt_init(void);
void bt_cmd_status(void);
void bt_cmd_sdp(void);
void bt_cmd_rfcomm(void);

#endif /* QK_BT_H */
