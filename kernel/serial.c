/* SPDX-License-Identifier: GPL-2.0-only */
#include "serial.h"
#include "io.h"

/*
 * 16550 UART on COM1, 115200 baud, 8N1, FIFO enabled.
 * Transmit and receive are polled (no serial IRQ in v0.1).
 */
void serial_init(void)
{
    outb(COM1_BASE + 1, 0x00); /* disable interrupts */
    outb(COM1_BASE + 3, 0x80); /* DLAB = 1 */
    outb(COM1_BASE + 0, 0x01); /* divisor low: 1 -> 115200 baud */
    outb(COM1_BASE + 1, 0x00); /* divisor high */
    outb(COM1_BASE + 3, 0x03); /* 8 bits, no parity, one stop bit */
    outb(COM1_BASE + 2, 0xC7); /* enable FIFO, clear, 14-byte threshold */
    outb(COM1_BASE + 4, 0x0B); /* IRQs enabled, RTS/DSR set */
}

void serial_putc(char c)
{
    while ((inb(COM1_BASE + 5) & 0x20) == 0)
        ;
    outb(COM1_BASE, (u8)c);
}

void serial_write(const char *s)
{
    while (*s)
        serial_putc(*s++);
}

int serial_try_getc(void)
{
    if (inb(COM1_BASE + 5) & 0x01)
        return (int)inb(COM1_BASE);
    return -1;
}
