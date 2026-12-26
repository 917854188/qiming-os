/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_PIC_H
#define QK_PIC_H

#include "types.h"

void pic_init(void);
void pic_eoi(u32 irq);
void pic_unmask(u32 irq);
void pic_mask(u32 irq);

#endif /* QK_PIC_H */
