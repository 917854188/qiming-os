/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_SHELL_H
#define QK_SHELL_H

#include "bootinfo.h"

/* Remember boot metadata for the shell's own commands (e820, etc.). */
void shell_init(const boot_info_t *bi);

/* Kernel thread entry point for the interactive shell. */
void shell_task(void);

/* Dynamic shell commands (used by loadable kernel modules).  Both return 0
 * on success or -1 on error (bad name, duplicate, table full, not found). */
int shell_register_command(const char *name, void (*fn)(char *arg));
int shell_unregister_command(const char *name);

#endif /* QK_SHELL_H */
