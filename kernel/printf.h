/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_PRINTF_H
#define QK_PRINTF_H

#include "types.h"
#include <stdarg.h>

int kvsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
int ksnprintf(char *buf, size_t n, const char *fmt, ...);
int kprintf(const char *fmt, ...);

#endif /* QK_PRINTF_H */
