/* SPDX-License-Identifier: GPL-2.0-only */
#include "panic.h"
#include "console.h"
#include "printf.h"
#include "io.h"
#include <stdarg.h>

void halt_forever(void)
{
    for (;;) {
        cli();
        hlt();
    }
}

void panic(const char *fmt, ...)
{
    char msg[1280];
    va_list ap;

    cli();
    va_start(ap, fmt);
    kvsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    console_write("\n");
    console_write("============================================================\n");
    console_write("  KERNEL PANIC - QimingOS\n");
    console_write("============================================================\n");
    kprintf("  %s\n", msg);
    console_write("  The system has been halted. Reboot to continue.\n");

    halt_forever();
}
