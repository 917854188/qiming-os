/* SPDX-License-Identifier: GPL-2.0-only */
#include "console.h"
#include "serial.h"
#include "vga.h"
#include "io.h"

/*
 * Unified kernel console: every character goes to COM1 (for automated tests
 * and headless use) and to the VGA text buffer (for a real display).
 * Writes are serialized by disabling interrupts for the duration.
 */

static void console_putc_unlocked(char c)
{
    if (c == '\n') {
        serial_putc('\r');
        serial_putc('\n');
        vga_putc('\n');
    } else if (c == '\r') {
        serial_putc('\r');
        vga_putc('\r');
    } else if (c == '\b') {
        serial_putc('\b');
        vga_putc('\b');
    } else if (c == '\t') {
        for (int i = 0; i < 4; i++) {
            serial_putc(' ');
            vga_putc(' ');
        }
    } else {
        serial_putc(c);
        vga_putc(c);
    }
}

void console_init(void)
{
    serial_init();
    vga_init();
}

void console_putc(char c)
{
    u64 flags = irq_save();
    console_putc_unlocked(c);
    irq_restore(flags);
}

void console_write(const char *s)
{
    u64 flags = irq_save();
    while (*s)
        console_putc_unlocked(*s++);
    irq_restore(flags);
}

void console_clear(void)
{
    u64 flags = irq_save();
    vga_clear();
    /* ANSI clear screen + home for terminals attached to the serial port. */
    serial_write("\x1b[2J\x1b[H");
    irq_restore(flags);
}
