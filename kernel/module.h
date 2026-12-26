/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QK_MODULE_H
#define QK_MODULE_H

#include "types.h"

/* Loadable kernel modules (M4 slice 3.4).  A module is an ELF64 relocatable
 * object (ET_REL) stored on the ramfs (e.g. /lib/modules/hello.ko) and
 * loaded with `insmod PATH`; see include/qiming/module.h for the module
 * API and kernel/module.c for the loader. */

#define MODULE_MAX 8

/* Load a module from a VFS path and call qiming_module_init().
 * Returns 0 or -errno (messages are printed to the kernel console). */
int module_load(const char *path);

/* Call qiming_module_exit() and free a loaded module.  Returns 0 or -errno. */
int module_unload(const char *name);

/* Print the loaded modules; returns the number of modules. */
int module_list(void);

/* Resolve an exported kernel symbol (NULL when not exported). */
u64 module_lookup_symbol(const char *name);

#endif /* QK_MODULE_H */
