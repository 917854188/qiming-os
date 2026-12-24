/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_PIT_H
#define QK_PIT_H

#include "types.h"

#define HZ 100

void pit_init(void);
void pit_irq(void);
u64 pit_ticks(void);
u64 pit_uptime_ms(void);

#endif /* QK_PIT_H */
