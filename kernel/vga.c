/* SPDX-License-Identifier: GPL-2.0-only */
#include "vga.h"
#include "layout.h"
#include "io.h"
#include "string.h"

/*
 * 80x25 VGA text-mode console. The text buffer lives at physical 0xB8000,
 * reached through the physmap (the kernel drops the low identity mapping).
 */
#define VGA_PHYS 0xB8000ULL
#define VGA_ATTR 0x07 /* light grey on black */

static volatile u16 *const vga_mem = (volatile u16 *const)(PHYS_BASE + VGA_PHYS);
static int vga_row;
static int vga_col;

static void vga_update_cursor(void)
{
    u16 pos = (u16)(vga_row * VGA_WIDTH + vga_col);
    outb(0x3D4, 0x0F);
    outb(0x3D5, (u8)(pos & 0xFF));
    outb(0x3D4, 0x0E);
    outb(0x3D5, (u8)((pos >> 8) & 0xFF));
}

static void vga_scroll(void)
{
    memmove((void *)vga_mem, (const void *)(vga_mem + VGA_WIDTH),
            (VGA_HEIGHT - 1) * VGA_WIDTH * sizeof(u16));
    for (int i = 0; i < VGA_WIDTH; i++)
        vga_mem[(VGA_HEIGHT - 1) * VGA_WIDTH + i] = (u16)(' ' | ((u16)VGA_ATTR << 8));
    vga_row = VGA_HEIGHT - 1;
}

void vga_clear(void)
{
    for (int i = 0; i < VGA_WIDTH * VGA_HEIGHT; i++)
        vga_mem[i] = (u16)(' ' | ((u16)VGA_ATTR << 8));
    vga_row = 0;
    vga_col = 0;
    vga_update_cursor();
}

void vga_init(void)
{
    vga_clear();
}

void vga_putc(char c)
{
    if (c == '\n') {
        vga_col = 0;
        vga_row++;
    } else if (c == '\r') {
        vga_col = 0;
    } else if (c == '\b') {
        if (vga_col > 0)
            vga_col--;
    } else if (c == '\t') {
        int next = (vga_col + 8) & ~7;
        while (vga_col < next) {
            vga_mem[vga_row * VGA_WIDTH + vga_col] =
                (u16)((u8)' ' | ((u16)VGA_ATTR << 8));
            if (++vga_col >= VGA_WIDTH) {
                vga_col = 0;
                if (++vga_row >= VGA_HEIGHT)
                    vga_scroll();
            }
        }
    } else {
        vga_mem[vga_row * VGA_WIDTH + vga_col] =
            (u16)((u8)c | ((u16)VGA_ATTR << 8));
        if (++vga_col >= VGA_WIDTH) {
            vga_col = 0;
            vga_row++;
        }
    }

    if (vga_row >= VGA_HEIGHT)
        vga_scroll();
    vga_update_cursor();
}
