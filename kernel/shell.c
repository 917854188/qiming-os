/* SPDX-License-Identifier: GPL-2.0-only */
#include "shell.h"
#include "console.h"
#include "printf.h"
#include "string.h"
#include "version.h"
#include "layout.h"
#include "io.h"
#include "pmm.h"
#include "kheap.h"
#include "pit.h"
#include "input.h"
#include "sched.h"
#include "proc.h"
#include "selftest.h"
#include "panic.h"

#define LINE_MAX 128

static const boot_info_t *g_bi;
static char line[LINE_MAX];

void shell_init(const boot_info_t *bi)
{
    g_bi = bi;
}

/* ---- demo threads ------------------------------------------------------ */

static void demo_task(void)
{
    const char *name = sched_current_name();
    kprintf("[demo] %s: hello from thread id %d\n", name, sched_current_id());
    for (int i = 1; i <= 4; i++) {
        kprintf("[demo] %s: step %d/4, yielding\n", name, i);
        sched_yield();
    }
    kprintf("[demo] %s: finished, exiting\n", name);
}

/* ---- commands ---------------------------------------------------------- */

static void cmd_help(void)
{
    kprintf("QimingOS shell commands:\n");
    kprintf("  help       show this help\n");
    kprintf("  about      system name, version and license\n");
    kprintf("  mem        physical memory and kernel heap statistics\n");
    kprintf("  e820       firmware memory map\n");
    kprintf("  threads    list scheduler threads\n");
    kprintf("  demo       spawn two demo threads to show preemptive scheduling\n");
    kprintf("  uptime     timer ticks since boot\n");
    kprintf("  sleep MS   sleep the shell thread for MS milliseconds\n");
    kprintf("  dmesg      show the kernel console ring buffer\n");
    kprintf("  echo TEXT  print TEXT\n");
    kprintf("  clear      clear the screen\n");
    kprintf("  runuser    load and run the embedded ring-3 init program\n  runfault   run a ring-3 program that faults; only that process dies\n  selftest   run kernel self-tests\n");
    kprintf("  fault      trigger a page fault (for testing exception reports)\n");
    kprintf("  reboot     reboot the machine\n");
    kprintf("  halt       stop the CPU\n");
    kprintf("  panic      trigger a kernel panic (for testing)\n");
}

static void cmd_about(void)
{
    kprintf("QimingOS %s \"%s\" (%s)\n", QK_VERSION, QK_CODENAME, QK_ARCH);
    kprintf("Kernel: Qiming Kernel, written from scratch in C and NASM.\n");
    kprintf("Boot: custom two-stage BIOS bootloader, no GRUB, no Multiboot.\n");
    kprintf("Features: 64-bit long mode, paging, PMM, kernel heap, IDT/PIC/PIT,\n");
    kprintf("          PS/2 keyboard, serial console, preemptive scheduler, shell,\n          ring-3 user mode with ELF64 loader and SYSCALL interface.\n");
    kprintf("License: GPL-2.0-only (open source).\n");
}

static void cmd_mem(void)
{
    u64 total = pmm_total_frames();
    u64 freef = pmm_free_frames_count();
    u64 alloc = 0, freeb = 0;
    kheap_stats(&alloc, &freeb);

    kprintf("physical memory: %llu MiB managed (%llu frames), %llu MiB free\n",
            total * 4 / 1024, total, freef * 4 / 1024);
    kprintf("kernel heap:     %llu KiB total, %llu KiB allocated, %llu KiB free, %llu blocks\n",
            kheap_size() / 1024, alloc / 1024, freeb / 1024, kheap_block_count());
}

static void cmd_e820(void)
{
    if (!g_bi) {
        kprintf("e820: no bootinfo\n");
        return;
    }
    const e820_entry_t *e820 = (const e820_entry_t *)phys_to_virt(g_bi->e820_addr);
    u32 count = g_bi->e820_count;
    if (count > 64)
        count = 64;
    kprintf("firmware memory map (%u entries):\n", count);
    for (u32 i = 0; i < count; i++) {
        kprintf("  [%u] 0x%016llx - 0x%016llx  len=0x%016llx  %s\n",
                i, e820[i].base, e820[i].base + e820[i].length, e820[i].length,
                e820[i].type == 1 ? "usable" : "reserved");
    }
}

static void cmd_threads(void)
{
    int count = 0;
    const thread_t *t = sched_threads(&count);
    kprintf("id  state     ticks  name\n");
    for (int i = 0; i < count; i++) {
        if (t[i].state == THREAD_UNUSED)
            continue;
        kprintf("%-3d %-9s %-6llu %s%s\n", t[i].id, sched_state_name(t[i].state),
                t[i].ticks, t[i].name, (t[i].state == THREAD_RUNNING) ? "  <- current" : "");
    }
}

static void cmd_demo(void)
{
    int a = sched_create("demo1", demo_task);
    int b = sched_create("demo2", demo_task);
    if (a < 0 || b < 0) {
        kprintf("demo: failed to create threads (thread table full?)\n");
        return;
    }
    kprintf("demo: spawned demo1 (id %d) and demo2 (id %d); yielding...\n", a, b);
    sched_yield();
}

static void cmd_uptime(void)
{
    kprintf("uptime: %llu ticks, %llu ms\n", pit_ticks(), pit_uptime_ms());
}

static bool parse_u64(const char *s, u64 *out)
{
    if (!s || !*s)
        return false;
    u64 v = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return false;
        if (v > (0xFFFFFFFFFFFFFFFFULL - 9) / 10)
            return false;
        v = v * 10 + (u64)(*s - '0');
    }
    *out = v;
    return true;
}

static void cmd_sleep(char *arg)
{
    u64 ms = 0;
    if (!parse_u64(arg, &ms) || ms > 60000) {
        kprintf("usage: sleep MILLISECONDS (0..60000)\n");
        return;
    }
    sched_sleep_ms(ms);
    kprintf("slept %llu ms\n", ms);
}

static void cmd_dmesg(void)
{
    char buf[4096];
    console_log_read(buf, sizeof(buf));
    kprintf("%s", buf);
    if (buf[0] && buf[strlen(buf) - 1] != '\n')
        kprintf("\n");
}

static void cmd_fault(void)
{
    /* Deliberate NULL write: the #PF handler reports RIP/CS/CR2 and halts. */
    volatile u64 *p = (volatile u64 *)0;
    *p = 0xDEAD;
}

static void cmd_clear(void)
{
    console_clear();
}

static void cmd_runuser(void)
{
    int status = -1;
    int pid = proc_spawn_init();
    if (pid < 0) {
        kprintf("runuser: failed to load the embedded init program\n");
        return;
    }
    kprintf("runuser: started pid %d (ring 3)\n", pid);
    if (proc_wait(pid, &status) != 0) {
        kprintf("runuser: wait failed\n");
        return;
    }
    kprintf("runuser: pid %d exited with status %d\n", pid, status);
}

static void cmd_runfault(void)
{
    int status = -1;
    int pid = proc_spawn_fault();
    if (pid < 0) {
        kprintf("runfault: failed to load the fault demo\n");
        return;
    }
    kprintf("runfault: started pid %d (ring 3)\n", pid);
    if (proc_wait(pid, &status) != 0) {
        kprintf("runfault: wait failed\n");
        return;
    }
    kprintf("runfault: pid %d exited with status %d\n", pid, status);
}

static void cmd_reboot(void)
{
    kprintf("rebooting...\n");
    /* Pulse the CPU reset line through the 8042 keyboard controller. */
    outb(0x64, 0xFE);
    for (;;)
        hlt();
}

static void cmd_halt(void)
{
    kprintf("system halted.\n");
    cli();
    for (;;)
        hlt();
}

/* ---- interpreter ------------------------------------------------------- */

static void shell_exec(char *cmdline)
{
    char *p = cmdline;
    while (*p == ' ' || *p == '\t')
        p++;
    if (*p == '\0')
        return;

    char *cmd = p;
    while (*p && *p != ' ' && *p != '\t')
        p++;
    char *arg = p;
    if (*p) {
        *p = '\0';
        arg = p + 1;
        while (*arg == ' ' || *arg == '\t')
            arg++;
    }

    if (strcmp(cmd, "help") == 0) {
        cmd_help();
    } else if (strcmp(cmd, "about") == 0 || strcmp(cmd, "uname") == 0) {
        cmd_about();
    } else if (strcmp(cmd, "mem") == 0) {
        cmd_mem();
    } else if (strcmp(cmd, "e820") == 0) {
        cmd_e820();
    } else if (strcmp(cmd, "threads") == 0) {
        cmd_threads();
    } else if (strcmp(cmd, "demo") == 0) {
        cmd_demo();
    } else if (strcmp(cmd, "uptime") == 0) {
        cmd_uptime();
    } else if (strcmp(cmd, "sleep") == 0) {
        cmd_sleep(arg);
    } else if (strcmp(cmd, "dmesg") == 0) {
        cmd_dmesg();
    } else if (strcmp(cmd, "fault") == 0) {
        cmd_fault();
    } else if (strcmp(cmd, "echo") == 0) {
        kprintf("%s\n", *arg ? arg : "");
    } else if (strcmp(cmd, "clear") == 0) {
        cmd_clear();
    } else if (strcmp(cmd, "runuser") == 0) {
        cmd_runuser();
    } else if (strcmp(cmd, "runfault") == 0) {
        cmd_runfault();
    } else if (strcmp(cmd, "selftest") == 0) {
        selftest_run();
    } else if (strcmp(cmd, "reboot") == 0) {
        cmd_reboot();
    } else if (strcmp(cmd, "halt") == 0) {
        cmd_halt();
    } else if (strcmp(cmd, "panic") == 0) {
        panic("panic requested by the user via shell");
    } else {
        kprintf("unknown command: %s (type 'help')\n", cmd);
    }
}

void shell_task(void)
{
    for (;;) {
        kprintf("qiming> ");
        size_t len = 0;

        for (;;) {
            char c;
            input_wait(&c);
            if (c == '\n') {
                kprintf("\n");
                line[len] = '\0';
                break;
            }
            if (c == '\b' || c == 0x7f) {
                if (len > 0) {
                    len--;
                    kprintf("\b \b");
                }
                continue;
            }
            if (c == 27)
                continue; /* ignore ESC */
            if (c >= 32 && c < 127 && len + 1 < LINE_MAX) {
                line[len++] = c;
                kprintf("%c", c);
            }
        }

        if (len > 0)
            shell_exec(line);
    }
}
