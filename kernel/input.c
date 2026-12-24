/* SPDX-License-Identifier: GPL-2.0-only */
#include "input.h"
#include "serial.h"
#include "io.h"

/*
 * Unified character input: PS/2 keyboard bytes are pushed from interrupt
 * context, serial bytes are polled from the shell thread. Both normalize
 * carriage return to newline so the shell sees one convention.
 */
#define INPUT_BUF_SIZE 256

static volatile char ring[INPUT_BUF_SIZE];
static volatile u32 head; /* next write index */
static volatile u32 tail; /* next read index */

void input_init(void)
{
    head = 0;
    tail = 0;
}

void input_push(char c)
{
    if (c == '\r')
        c = '\n';
    u32 next = (head + 1) % INPUT_BUF_SIZE;
    if (next == tail)
        return; /* buffer full: drop */
    ring[head] = c;
    head = next;
}

bool input_try_getchar(char *out)
{
    if (tail != head) {
        *out = ring[tail];
        tail = (tail + 1) % INPUT_BUF_SIZE;
        return true;
    }

    int c = serial_try_getc();
    if (c >= 0) {
        *out = (c == '\r') ? '\n' : (char)c;
        return true;
    }
    return false;
}

void input_wait(char *out)
{
    while (!input_try_getchar(out))
        hlt();
}
