/* SPDX-License-Identifier: GPL-2.0-only */
#include "serial.h"
#include "input.h"
#include "io.h"

/*
 * 16550 UART on COM1, 115200 baud, 8N1, FIFO enabled.
 * Transmit is polled. Receive is interrupt driven (IRQ4) so a burst of
 * input (for example a pasted command line that fills the 16-byte FIFO)
 * is drained into the kernel input ring as soon as it arrives instead of
 * waiting for the shell to poll it; the shell's polling path still reads
 * the UART directly when interrupts are disabled (inside a syscall).
 */
void serial_init(void)
{
    outb(COM1_BASE + 1, 0x00); /* disable interrupts */
    outb(COM1_BASE + 3, 0x80); /* DLAB = 1 */
    outb(COM1_BASE + 0, 0x01); /* divisor low: 1 -> 115200 baud */
    outb(COM1_BASE + 1, 0x00); /* divisor high */
    outb(COM1_BASE + 3, 0x03); /* 8 bits, no parity, one stop bit */
    outb(COM1_BASE + 2, 0x07); /* enable FIFO, clear, 1-byte trigger */
    outb(COM1_BASE + 4, 0x01); /* receive-data-available interrupt only */
}

void serial_irq_handler(void)
{
    (void)inb(COM1_BASE + 5); /* read LSR to clear error/timeout flags */
    while (inb(COM1_BASE + 5) & 0x01) {
        char c = (char)inb(COM1_BASE);
        input_push(c);
    }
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
