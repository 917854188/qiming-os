/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_PANIC_H
#define QK_PANIC_H

#include "types.h"

void panic(const char *fmt, ...) __attribute__((noreturn));
void halt_forever(void) __attribute__((noreturn));

#endif /* QK_PANIC_H */
