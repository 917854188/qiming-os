/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_SHELL_H
#define QK_SHELL_H

#include "bootinfo.h"

/* Remember boot metadata for the shell's own commands (e820, etc.). */
void shell_init(const boot_info_t *bi);

/* Kernel thread entry point for the interactive shell. */
void shell_task(void);

#endif /* QK_SHELL_H */
