/* SPDX-License-Identifier: GPL-2.0-only */
#include "pic.h"
#include "io.h"

/*
 * 8259A PIC remapped from vectors 0x08..0x0F / 0x70..0x77 to
 * 0x20..0x27 and 0x28..0x2F so they no longer collide with CPU exceptions.
 */
#define PIC1_CMD  0x20
#define PIC1_DATA 0x21
#define PIC2_CMD  0xA0
#define PIC2_DATA 0xA1

void pic_init(void)
{
    outb(PIC1_CMD, 0x11); /* ICW1: init + ICW4 needed */
    io_wait();
    outb(PIC2_CMD, 0x11);
    io_wait();
    outb(PIC1_DATA, 0x20); /* ICW2: master offset 0x20 */
    io_wait();
    outb(PIC2_DATA, 0x28); /* ICW2: slave offset 0x28 */
    io_wait();
    outb(PIC1_DATA, 0x04); /* ICW3: slave on IRQ2 */
    io_wait();
    outb(PIC2_DATA, 0x02); /* ICW3: slave cascade identity */
    io_wait();
    outb(PIC1_DATA, 0x01); /* ICW4: 8086 mode */
    io_wait();
    outb(PIC2_DATA, 0x01);
    io_wait();

    /* Mask everything; drivers unmask what they need. */
    outb(PIC1_DATA, 0xFF);
    outb(PIC2_DATA, 0xFF);
}

void pic_unmask(u32 irq)
{
    u16 port = (irq < 8) ? PIC1_DATA : PIC2_DATA;
    u8 bit = (u8)(irq < 8 ? irq : irq - 8);
    outb(port, (u8)(inb(port) & ~(1u << bit)));
    if (irq >= 8)
        outb(PIC1_DATA, (u8)(inb(PIC1_DATA) & ~(1u << 2))); /* cascade line */
}

void pic_mask(u32 irq)
{
    u16 port = (irq < 8) ? PIC1_DATA : PIC2_DATA;
    u8 bit = (u8)(irq < 8 ? irq : irq - 8);
    outb(port, (u8)(inb(port) | (1u << bit)));
}

void pic_eoi(u32 irq)
{
    if (irq >= 8)
        outb(PIC2_CMD, 0x20);
    outb(PIC1_CMD, 0x20);
}
