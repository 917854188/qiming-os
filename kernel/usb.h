/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_USB_H
#define QK_USB_H

#include "types.h"

struct usb_bulk_endpoint {
    int addr;
    int low_speed;
    int ep0_max;
    u8 ep_in;
    u8 ep_out;
    u8 if_num;
    u16 ep_in_max;
    u16 ep_out_max;
};

/* UHCI host controller, USB core enumeration and a HID boot keyboard. */
void usb_init(void);
void usb_poll(void);
void usb_list(void);

/* Bulk transfer over the shared control queue head, split into chained
 * max-packet TDs (up to 512 bytes).  Returns bytes transferred on success
 * (IN: received, OUT: len) or -1 on error. */
int usb_bulk_transfer(const struct usb_bulk_endpoint *ep, int in, u8 *buf,
                      u16 len, int *toggle);

/* Attach a USB mass-storage device (Bulk-Only Transport); usbmsd.c. */
void usb_msd_attach(const struct usb_bulk_endpoint *ep, const char *product);

#endif /* QK_USB_H */
