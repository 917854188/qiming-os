/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_VGA_H
#define QK_VGA_H

#include "types.h"

#define VGA_WIDTH  80
#define VGA_HEIGHT 25

void vga_init(void);
void vga_clear(void);
void vga_putc(char c);

#endif /* QK_VGA_H */
