/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_USB_H
#define QK_USB_H

#include "types.h"

/* UHCI host controller, USB core enumeration and a HID boot keyboard. */
void usb_init(void);
void usb_poll(void);
void usb_list(void);

#endif /* QK_USB_H */
