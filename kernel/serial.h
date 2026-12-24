/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_SERIAL_H
#define QK_SERIAL_H

#include "types.h"

#define COM1_BASE 0x3F8

void serial_init(void);
void serial_putc(char c);
void serial_write(const char *s);
/* Returns the next byte (0..255) or -1 if the UART receive FIFO is empty. */
int serial_try_getc(void);
/* IRQ4 handler: drains the receive FIFO into the kernel input ring. */
void serial_irq_handler(void);

#endif /* QK_SERIAL_H */
