/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * hello.ko: a demonstration loadable kernel module (M4 slice 3.4).
 * Compiled as an ELF64 relocatable object and loaded from
 * /lib/modules/hello.ko with `insmod /lib/modules/hello.ko`.
 * It registers the `hello` shell command.
 */
#include <qiming/module.h>

static char *msg;
static int hello_calls;

static void cmd_hello(char *arg)
{
    hello_calls++;
    kprintf("hello from a kernel module (call %d", hello_calls);
    if (arg && *arg)
        kprintf(", arg: %s", arg);
    kprintf(")\n");
}

int qiming_module_init(void)
{
    hello_calls = 0;
    msg = kmalloc(64);
    if (!msg)
        return -1;
    memcpy(msg, "hello from a kernel module", 26);
    if (shell_register_command("hello", cmd_hello) != 0) {
        kfree(msg);
        msg = 0;
        return -1;
    }
    kprintf("[hello.ko] init: registered the 'hello' command\n");
    return 0;
}

void qiming_module_exit(void)
{
    shell_unregister_command("hello");
    if (msg) {
        kfree(msg);
        msg = 0;
    }
    kprintf("[hello.ko] exit: unregistered the 'hello' command\n");
}
