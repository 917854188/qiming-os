/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_CONSOLE_H
#define QK_CONSOLE_H

#include "types.h"

void console_init(void);
void console_clear(void);
void console_putc(char c);
void console_write(const char *s);
/* Write exactly n bytes from s (not necessarily NUL-terminated). */
void console_write_n(const char *s, size_t n);
/* Copy the most recent console output (kernel ring buffer) into buf as a
 * NUL-terminated string and return its length. max must be > 0. */
size_t console_log_read(char *buf, size_t max);

#endif /* QK_CONSOLE_H */
