/* SPDX-License-Identifier: GPL-2.0-only */
#include "types.h"
#include "layout.h"
#include "bootinfo.h"
#include "version.h"
#include "console.h"
#include "printf.h"
#include "panic.h"
#include "cpu.h"
#include "io.h"
#include "paging.h"
#include "pmm.h"
#include "kheap.h"
#include "vfs.h"
#include "blk.h"
#include "qfs.h"
#include "pic.h"
#include "pit.h"
#include "keyboard.h"
#include "input.h"
#include "idt.h"
#include "sched.h"
#include "proc.h"
#include "syscall.h"
#include "shell.h"
#include "net.h"
#include "usb.h"
#include "bt.h"
#include "acpi.h"

static void print_banner(void)
{
    kprintf("\n");
    kprintf("   ___  _   _ ___ __  __ ___ _   _  ___  ___ \n");
    kprintf("  / _ \\| | | |_ _|  \\/  |_ _| \\ | |/ __|/ _ \\\n");
    kprintf(" | (_) | |_| || || |\\/| || ||  \\| | (_ | (_) |\n");
    kprintf("  \\__\\_\\\\___/|___|_|  |_|___|_|\\_|\\___|\\___/\n");
    kprintf("\n");
    kprintf("  QimingOS %s \"%s\" -- %s\n", QK_VERSION, QK_CODENAME, QK_ARCH);
    kprintf("  An open-source operating system built from scratch.\n");
    kprintf("  Copyright (c) 2026 QimingOS Contributors -- GPL-2.0-only\n\n");
}

void kernel_main(boot_info_t *bi)
{
    console_init();
    print_banner();

    if (bi->magic != BOOTINFO_MAGIC)
        panic("bad bootinfo magic 0x%x (expected 0x%x)", bi->magic, BOOTINFO_MAGIC);

    kprintf("[boot] Qiming Kernel %s starting\n", QK_VERSION);
    kprintf("[boot] bootinfo: kernel %u KiB loaded at physical 0x%llx, entry 0x%llx, %u E820 entries\n",
            (u32)(bi->kernel_size / 1024), bi->kernel_phys, bi->kernel_entry, bi->e820_count);

    /* 1. Install the kernel's own GDT while the low identity map still exists. */
    gdt_init();
    kprintf("[ ok ] gdt: kernel GDT loaded (code 0x08, data 0x10)\n");

    /* 2. Drop the low identity mapping; kernel + physmap stay mapped high. */
    paging_init();
    kprintf("[ ok ] paging: identity map removed; kernel at 0x%llx, physmap at 0x%llx\n",
            (u64)KERNEL_WINDOW_BASE, (u64)PHYS_BASE);

    /* 3. Physical memory manager from the firmware memory map. */
    pmm_init(bi);
    kprintf("[ ok ] pmm: %llu MiB managed, %llu KiB free\n",
            pmm_total_frames() * 4 / 1024, pmm_free_frames_count() * 4);

    /* 3b. Map RAM above 1 GiB into the high physmap so the PMM can hand it out. */
    if (!paging_physmap_extend(pmm_top_phys()))
        panic("cannot extend physmap above 1 GiB");
    u64 mapped_mib = MIN(pmm_top_phys(), MAX_PHYS_MEM) / (1024 * 1024);
    kprintf("[ ok ] paging: physmap covers %llu MiB (low 1 GiB at 0x%llx, high at 0x%llx)\n",
            mapped_mib, (u64)PHYS_BASE, (u64)PHYSMAP_HIGH_BASE);

    /* 4. Kernel heap (2 MiB from the PMM). */
    kheap_init();
    kprintf("[ ok ] kheap: %llu KiB ready\n", kheap_size() / 1024);

    /* 4b. Ramfs mounted from the embedded initrd, then block devices. */
    if (!vfs_init())
        panic("cannot mount ramfs: bad or missing initrd");
    kprintf("[ ok ] vfs: ramfs mounted at / (%u files, %llu bytes)\n",
            vfs_file_count(), vfs_bytes_total());
#ifdef CONFIG_DEV
    vfs_dev_init();
    kprintf("[ ok ] dev: /dev/null, /dev/zero, /dev/console, /dev/tty, /dev/tty0, /dev/ttyS0, /dev/kbd0, /dev/mem\n");
#endif
    blk_init();
#ifdef CONFIG_QFS
    qfs_init();
#endif
    /* 4c. PCI enumeration and the e1000 NIC. */
    net_init();

    /* 5. Interrupt infrastructure. Interrupts stay disabled until the end. */
    idt_init();
    pic_init();
    pit_init();
    keyboard_init();
    input_init();
    kprintf("[ ok ] idt: %d gates; pic remapped to 0x20/0x28; pit at %d Hz; input ready\n",
            49, HZ);

    /* 6. Scheduler, process table, system calls and shell. */
    sched_init();
    proc_init();
    syscall_init();
    kprintf("[ ok ] syscall: user mode ready (ring 3 selectors 0x23/0x1B, SYSCALL/SYSRET)\n");
    shell_init(bi);

    pic_unmask(2); /* cascade line for the slave PIC (kept enabled for completeness) */
    pic_unmask(4); /* COM1 receive interrupt keeps input bursts from overrunning the FIFO */
    sti();
    kprintf("[ ok ] scheduler: preemption enabled at %d Hz\n", HZ);

    /* 6b. USB host controller, device enumeration and the HID keyboard. */
    usb_init();

    /* 6c. Bluetooth host stack (HCI, L2CAP, SDP, RFCOMM). */
    bt_init();

    /* 6d. ACPI tables for power management (S5 power off, reset register). */
    acpi_init();

    /* Start /sbin/init from the ramfs as the first user process.  Wait for
     * it to exit before creating the shell thread so the boot log order is
     * deterministic on every machine. */
    int init_pid = proc_spawn_init();
    if (init_pid < 0)
        panic("cannot start /sbin/init");
    kprintf("[boot] started /sbin/init as pid %d\n", init_pid);
    int init_status = -1;
    if (proc_wait(init_pid, &init_status) != 0)
        panic("init wait failed");
    kprintf("[boot] /sbin/init exited with status %d\n", init_status);

    /* Keep preemption off until the banner is out: the new shell thread
     * must not print its first prompt before "boot complete". */
    u64 flags = irq_save();
    int id = sched_create("shell", shell_task);
    if (id < 0) {
        irq_restore(flags);
        panic("sched_create(shell) failed");
    }
    kprintf("[boot] boot complete. Entering idle loop.\n");
    irq_restore(flags);

    for (;;)
        hlt();
}
