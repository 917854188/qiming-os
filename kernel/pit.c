/* SPDX-License-Identifier: GPL-2.0-only */
#include "pit.h"
#include "io.h"
#include "pic.h"
#include "sched.h"
#include "usb.h"

/*
 * 8253/8254 PIT channel 0 in mode 2 (rate generator) at 100 Hz.
 * Every tick drives the scheduler's time slice counter.
 */
#define PIT_CH0   0x40
#define PIT_CMD   0x43
#define PIT_FREQ  1193182UL

static volatile u64 ticks;

void pit_init(void)
{
    u32 divisor = (u32)(PIT_FREQ / HZ);
    outb(PIT_CMD, 0x36); /* channel 0, lobyte/hibyte, mode 3 (square wave) */
    outb(PIT_CH0, (u8)(divisor & 0xFF));
    outb(PIT_CH0, (u8)((divisor >> 8) & 0xFF));
    pic_unmask(0);
}

void pit_irq(void)
{
    ticks++;
    sched_tick();
    usb_poll();
}

u64 pit_ticks(void)
{
    return ticks;
}

u64 pit_uptime_ms(void)
{
    return ticks * (1000 / HZ);
}
