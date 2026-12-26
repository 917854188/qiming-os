/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_INPUT_H
#define QK_INPUT_H

#include "types.h"

void input_init(void);
void input_push(char c);
bool input_try_getchar(char *out);
void input_wait(char *out);

#endif /* QK_INPUT_H */
