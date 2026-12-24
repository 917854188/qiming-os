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

#define LOG_RING_SIZE 8192
static char log_ring[LOG_RING_SIZE];
static u32 log_head;   /* next write index */
static u64 log_total;  /* total characters ever logged */

static void log_putc(char c)
{
    log_ring[log_head] = c;
    log_head = (log_head + 1) % LOG_RING_SIZE;
    log_total++;
}

static void console_putc_unlocked(char c)
{
    log_putc(c);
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

void console_write_n(const char *s, size_t n)
{
    u64 flags = irq_save();
    for (size_t i = 0; i < n; i++)
        console_putc_unlocked(s[i]);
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

size_t console_log_read(char *buf, size_t max)
{
    if (!buf || max == 0)
        return 0;

    u64 flags = irq_save();
    size_t n = (size_t)MIN(log_total, (u64)(LOG_RING_SIZE - 1));
    if (n > max - 1)
        n = max - 1;
    /* When the caller's buffer is smaller than the ring, return the NEWEST
     * n bytes: start from log_head - n, not from the oldest retained byte. */
    u64 start = (log_head + LOG_RING_SIZE - n) % LOG_RING_SIZE;
    for (size_t i = 0; i < n; i++)
        buf[i] = log_ring[(start + i) % LOG_RING_SIZE];
    buf[n] = '\0';
    irq_restore(flags);
    return n;
}
