/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_CONSOLE_H
#define QK_CONSOLE_H

#include "types.h"

void console_init(void);
void console_clear(void);
void console_putc(char c);
void console_write(const char *s);

#endif /* QK_CONSOLE_H */
