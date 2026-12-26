/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QIMING_MODULE_H
#define QIMING_MODULE_H

/*
 * Interface for loadable QimingOS kernel modules.
 *
 * A module is a relocatable ELF64 object file (ET_REL, EM_X86_64) packed into
 * the initrd (for example /lib/modules/hello.ko) and loaded from the kernel
 * shell with `insmod PATH`.  The loader copies the SHF_ALLOC sections into
 * the kernel heap, resolves undefined symbols against the exported table in
 * kernel/module.c and applies the RELA relocations.  A module must define
 * `int qiming_module_init(void)` (returning 0 on success) and may define
 * `void qiming_module_exit(void)`, which is called by `rmmod NAME`.
 *
 * Modules are built with the kernel's flags in -fno-pic mode so that extern
 * calls and section-relative accesses need only PC32/PLT32/64/32/32S
 * relocations.
 */

/* Exported kernel symbols available to modules. */
int kprintf(const char *fmt, ...);
int shell_register_command(const char *name, void (*fn)(char *arg));
int shell_unregister_command(const char *name);
void *kmalloc(unsigned long size);
void kfree(void *ptr);
void *memset(void *dst, int c, unsigned long n);
void *memcpy(void *dst, const void *src, unsigned long n);
int strcmp(const char *a, const char *b);
void sched_sleep_ms(unsigned long ms);

/* Entry points a module is expected to define:
 *   int  qiming_module_init(void);
 *   void qiming_module_exit(void);
 */

#endif /* QIMING_MODULE_H */
