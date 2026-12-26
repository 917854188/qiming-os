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
#include "vfs.h"
#include "blk.h"
#include "qfs.h"
#include "module.h"
#include "pci.h"
#include "net.h"
#include "usb.h"
#include "bt.h"
#include "acpi.h"
#include "fat.h"

#define LINE_MAX 128
#define DYN_CMD_MAX 8
#define DYN_CMD_NAME 32

static const boot_info_t *g_bi;
static char line[LINE_MAX];

struct dyn_cmd {
    char name[DYN_CMD_NAME];
    void (*fn)(char *arg);
    int used;
};

static struct dyn_cmd dyn_cmds[DYN_CMD_MAX];

int shell_register_command(const char *name, void (*fn)(char *arg))
{
    if (!name || !*name || !fn)
        return -1;
    if (strlen(name) >= DYN_CMD_NAME)
        return -1;
    for (int i = 0; i < DYN_CMD_MAX; i++) {
        if (dyn_cmds[i].used && strcmp(dyn_cmds[i].name, name) == 0)
            return -1;
    }
    for (int i = 0; i < DYN_CMD_MAX; i++) {
        if (dyn_cmds[i].used)
            continue;
        strcpy(dyn_cmds[i].name, name);
        dyn_cmds[i].fn = fn;
        dyn_cmds[i].used = 1;
        return 0;
    }
    return -1;
}

int shell_unregister_command(const char *name)
{
    if (!name)
        return -1;
    for (int i = 0; i < DYN_CMD_MAX; i++) {
        if (dyn_cmds[i].used && strcmp(dyn_cmds[i].name, name) == 0) {
            dyn_cmds[i].used = 0;
            dyn_cmds[i].name[0] = '\0';
            dyn_cmds[i].fn = 0;
            return 0;
        }
    }
    return -1;
}

static struct dyn_cmd *dyn_cmd_find(const char *name)
{
    for (int i = 0; i < DYN_CMD_MAX; i++) {
        if (dyn_cmds[i].used && strcmp(dyn_cmds[i].name, name) == 0)
            return &dyn_cmds[i];
    }
    return 0;
}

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
    kprintf("  ls [PATH]  list a ramfs directory (default /)\n");
    kprintf("  cat PATH   print a ramfs file\n");
    kprintf("  lsblk      list block devices\n");
    kprintf("  blkread DEV LBA [COUNT]  hex-dump sectors of a block device\n");
    kprintf("  fatls DEV [PATH]  list a FAT32 volume or directory (read-only)\n");
    kprintf("  fatcat DEV PATH   print a file from a FAT32 volume\n");
    kprintf("  mkfs DEV   format a block device as QFS1 (persistent filesystem)\n");
    kprintf("  mount [DEV]  mount a QFS1 disk at /disk (auto-mounted at boot)\n");
    kprintf("  insmod PATH  load an ELF64 kernel module\n");
    kprintf("  rmmod NAME   unload a kernel module\n");
    kprintf("  lsmod        list loaded kernel modules\n");
    kprintf("  lspci        list PCI devices\n");
    kprintf("  lsusb        list USB devices\n");
    kprintf("  bt           show the Bluetooth controller state\n");
    kprintf("  btsdp        run an SDP service search over the virtual controller\n");
    kprintf("  btrfcomm     open an RFCOMM channel and echo a test frame\n");
    kprintf("  net          show the e1000 NIC, MAC address and IPv4 configuration\n");
    kprintf("  dhcp         configure IPv4 on the e1000 NIC with DHCP\n");
    kprintf("  ping IP [COUNT]  send ICMP echo requests\n");
    kprintf("  dns HOSTNAME resolve a host name (/etc/hosts or DNS)\n");
    for (int i = 0; i < DYN_CMD_MAX; i++) {
        if (dyn_cmds[i].used)
            kprintf("  %s (module command)\n", dyn_cmds[i].name);
    }
    kprintf("  run PATH [ARGS...]  run a program from the ramfs in ring 3\n");
    kprintf("  runuser    run /sbin/init from the ramfs in ring 3\n");
    kprintf("  runfault   run a ring-3 program that faults; only that process dies\n");
    kprintf("  selftest   run kernel self-tests\n");
    kprintf("  fault      trigger a page fault (for testing exception reports)\n");
    kprintf("  acpi       show ACPI tables and power management state\n");
    kprintf("  poweroff   power off the machine via ACPI S5\n");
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
    kprintf("          PS/2 keyboard, serial console, preemptive scheduler, shell,\n          ramfs/VFS with embedded initrd, block layer (ramdisk, ATA PIO),\n          ring-3 user mode with ELF64 loader, SYSCALL interface and\n          file/process syscalls (open/read/write/getdents64/fork/execve/wait4).\n");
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
    /* The ring buffer can hold up to 8 KiB; kprintf formats through a 1 KiB
     * scratch buffer, so write the log straight to the console instead. */
    char buf[8192];
    console_log_read(buf, sizeof(buf));
    console_write(buf);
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

static void trim_trailing(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t'))
        s[--n] = '\0';
}

static void cmd_ls(char *arg)
{
    trim_trailing(arg);
    const char *path = *arg ? arg : "/";
    struct vfs_node *dir = vfs_lookup(path);
    if (!dir) {
        kprintf("ls: %s: no such file or directory\n", path);
        return;
    }
    if (dir->type != VFS_TYPE_DIR) {
        kprintf("%s\n", dir->name);
        return;
    }
    size_t plen = strlen(path);
    int need_slash = !(plen > 0 && path[plen - 1] == '/');
    for (u32 i = 0; ; i++) {
        char name[VFS_NAME_MAX];
        if (!vfs_readdir(dir, i, name, sizeof(name)))
            break;
        char full[VFS_PATH_MAX];
        ksnprintf(full, sizeof(full), "%s%s%s", path, need_slash ? "/" : "", name);
        struct vfs_node *c = vfs_lookup(full);
        kprintf("%s%s\n", name, (c && c->type == VFS_TYPE_DIR) ? "/" : "");
    }
}

static void cmd_cat(char *arg)
{
    trim_trailing(arg);
    if (!*arg) {
        kprintf("usage: cat PATH\n");
        return;
    }
    struct vfs_node *node = vfs_lookup(arg);
    if (!node) {
        kprintf("cat: %s: no such file\n", arg);
        return;
    }
    if (node->type != VFS_TYPE_FILE) {
        kprintf("cat: %s: is a directory\n", arg);
        return;
    }
    u64 size = 0;
    const u8 *data = vfs_file_data(node, &size);
    if (size)
        console_write_n((const char *)data, (size_t)size);
    if (size == 0 || data[size - 1] != '\n')
        kprintf("\n");
}

static void cmd_lspci(void)
{
    pci_list();
}

static void cmd_lsusb(void)
{
    usb_list();
}

static void cmd_bt(void)
{
    bt_cmd_status();
}

static void cmd_btsdp(void)
{
    bt_cmd_sdp();
}

static void cmd_btrfcomm(void)
{
    bt_cmd_rfcomm();
}

static void cmd_net(void)
{
    net_status();
}

static void cmd_dhcp(void)
{
    net_dhcp();
}

static void cmd_ping(char *arg)
{
    net_ping_cmd(arg);
}

static void cmd_dns(char *arg)
{
    net_dns_cmd(arg);
}

static void cmd_lsblk(void)
{
    int n = blk_device_count();
    kprintf("dev   sector_size  sectors\n");
    for (int i = 0; i < n; i++) {
        struct blockdev *d = blk_get(i);
        kprintf("%-5s %-12u %llu\n", d->name, d->sector_size, d->sector_count);
    }
}

static void cmd_blkread(char *arg)
{
    char *p = arg;
    while (*p == ' ' || *p == '\t')
        p++;
    char *devname = p;
    while (*p && *p != ' ' && *p != '\t')
        p++;
    if (*p)
        *p++ = '\0';
    while (*p == ' ' || *p == '\t')
        p++;
    char *lba_s = p;
    while (*p && *p != ' ' && *p != '\t')
        p++;
    if (*p)
        *p++ = '\0';
    while (*p == ' ' || *p == '\t')
        p++;
    char *count_s = p;
    while (*p && *p != ' ' && *p != '\t')
        p++;
    if (*p)
        *p = '\0';

    u64 lba = 0, count = 1;
    bool ok = *devname && parse_u64(lba_s, &lba) &&
              (!*count_s || parse_u64(count_s, &count));
    if (!ok || count == 0 || count > 4) {
        kprintf("usage: blkread DEV LBA [COUNT]  (COUNT 1..4)\n");
        return;
    }
    struct blockdev *d = blk_find(devname);
    if (!d) {
        kprintf("blkread: no such device: %s\n", devname);
        return;
    }
    if (d->sector_size != BLK_SECTOR_SIZE) {
        kprintf("blkread: unsupported sector size %u\n", d->sector_size);
        return;
    }
    u8 buf[4 * BLK_SECTOR_SIZE];
    if (blk_read(d, lba, (u32)count, buf) != 0) {
        kprintf("blkread: read failed (lba %llu)\n", lba);
        return;
    }
    for (u32 s = 0; s < (u32)count; s++) {
        kprintf("sector %llu:", lba + s);
        for (u32 i = 0; i < 16; i++)
            kprintf(" %02x", buf[s * BLK_SECTOR_SIZE + i]);
        kprintf("\n");
    }
}

static void cmd_fatls(char *arg)
{
    char *p = arg;
    while (*p == ' ' || *p == '\t')
        p++;
    if (!*p) {
        kprintf("usage: fatls DEV [PATH]\n");
        return;
    }
    char *devname = p;
    while (*p && *p != ' ' && *p != '\t')
        p++;
    char *path = "/";
    if (*p) {
        *p++ = '\0';
        while (*p == ' ' || *p == '\t')
            p++;
        if (*p)
            path = p;
    }
    fat_list(devname, path);
}

static void cmd_fatcat(char *arg)
{
    static u8 buf[65536];
    char *p = arg;
    while (*p == ' ' || *p == '\t')
        p++;
    if (!*p) {
        kprintf("usage: fatcat DEV PATH\n");
        return;
    }
    char *devname = p;
    while (*p && *p != ' ' && *p != '\t')
        p++;
    if (!*p) {
        kprintf("usage: fatcat DEV PATH\n");
        return;
    }
    *p++ = '\0';
    while (*p == ' ' || *p == '\t')
        p++;
    if (!*p) {
        kprintf("usage: fatcat DEV PATH\n");
        return;
    }
    u32 len = 0;
    if (fat_read_file(devname, p, buf, sizeof(buf), &len) != 0)
        return;
    console_write_n((const char *)buf, (size_t)len);
    if (len == 0 || buf[len - 1] != '\n')
        kprintf("\n");
}

/* Run a program stored in the ramfs: `run PATH [ARGS...]`. A bare name is
 * looked up in /bin. Double quotes group words that contain spaces. */
static void cmd_mkfs(char *arg)
{
    char *p = arg;
    while (*p == ' ' || *p == '\t')
        p++;
    char *devname = p;
    while (*p && *p != ' ' && *p != '\t')
        p++;
    if (*p)
        *p = '\0';
    if (!*devname) {
        kprintf("usage: mkfs DEV\n");
        return;
    }
    struct blockdev *d = blk_find(devname);
    if (!d) {
        kprintf("mkfs: no such device: %s\n", devname);
        return;
    }
    if (qfs_mkfs(d) != 0) {
        kprintf("mkfs: cannot format %s (device too small or I/O error)\n", devname);
        return;
    }
    kprintf("mkfs: %s formatted as QFS1 (%llu blocks, %llu KiB data area)\n",
            devname, d->sector_count,
            (d->sector_count > QFS_DATA_LBA) ? (d->sector_count - QFS_DATA_LBA) / 2 : 0);
}

static void cmd_mount(char *arg)
{
    char *p = arg;
    while (*p == ' ' || *p == '\t')
        p++;
    char *devname = p;
    while (*p && *p != ' ' && *p != '\t')
        p++;
    if (*p)
        *p = '\0';
    if (qfs_mounted()) {
        kprintf("mount: already mounted (%s at /disk)\n", qfs_dev_name());
        return;
    }
    if (*devname) {
        struct blockdev *d = blk_find(devname);
        if (!d) {
            kprintf("mount: no such device: %s\n", devname);
            return;
        }
        if (!qfs_mount_dev(d))
            kprintf("mount: %s: not a valid QFS1 filesystem\n", devname);
        return;
    }
    qfs_init();
}

static void cmd_run(char *arg)
{
    char store[LINE_MAX];
    char *argv[16];
    int argc = 0;
    size_t si = 0;
    char *p = arg;

    while (*p) {
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        if (argc >= 16) {
            kprintf("run: too many arguments\n");
            return;
        }
        argv[argc++] = &store[si];
        bool quote = false;
        while (*p && (quote || (*p != ' ' && *p != '\t'))) {
            if (*p == '"') {
                quote = !quote;
                p++;
                continue;
            }
            if (si + 1 >= sizeof(store)) {
                kprintf("run: command line too long\n");
                return;
            }
            store[si++] = *p++;
        }
        store[si++] = '\0';
    }
    if (argc == 0) {
        kprintf("usage: run PATH [ARGS...]\n");
        return;
    }

    char path[VFS_PATH_MAX];
    if (argv[0][0] == '/')
        ksnprintf(path, sizeof(path), "%s", argv[0]);
    else
        ksnprintf(path, sizeof(path), "/bin/%s", argv[0]);

    int status = -1;
    /* Keep preemption off from spawn until the "started" line is out, so a
     * freshly runnable child can never print before its parent shell does. */
    u64 flags = irq_save();
    int pid = proc_spawn_path_argv(path, (const char *const *)argv, argc);
    if (pid < 0) {
        irq_restore(flags);
        kprintf("run: cannot start %s\n", path);
        return;
    }
    kprintf("run: started pid %d (ring 3)\n", pid);
    irq_restore(flags);
    if (proc_wait(pid, &status) != 0) {
        kprintf("run: wait failed\n");
        return;
    }
    kprintf("run: pid %d exited with status %d\n", pid, status);
}

static void cmd_runuser(void)
{
    int status = -1;
    u64 flags = irq_save();
    int pid = proc_spawn_init();
    if (pid < 0) {
        irq_restore(flags);
        kprintf("runuser: failed to load /sbin/init from the ramfs\n");
        return;
    }
    kprintf("runuser: started pid %d (ring 3)\n", pid);
    irq_restore(flags);
    if (proc_wait(pid, &status) != 0) {
        kprintf("runuser: wait failed\n");
        return;
    }
    kprintf("runuser: pid %d exited with status %d\n", pid, status);
}

static void cmd_runfault(void)
{
    int status = -1;
    u64 flags = irq_save();
    int pid = proc_spawn_fault();
    if (pid < 0) {
        irq_restore(flags);
        kprintf("runfault: failed to load the fault demo\n");
        return;
    }
    kprintf("runfault: started pid %d (ring 3)\n", pid);
    irq_restore(flags);
    if (proc_wait(pid, &status) != 0) {
        kprintf("runfault: wait failed\n");
        return;
    }
    kprintf("runfault: pid %d exited with status %d\n", pid, status);
}

static void cmd_reboot(void)
{
    /* ACPI reset register when firmware provides one; 8042 fallback. */
    acpi_reboot();
}

static void cmd_halt(void)
{
    kprintf("system halted.\n");
    cli();
    for (;;)
        hlt();
}

static void cmd_acpi(void)
{
    acpi_list();
}

static void cmd_poweroff(void)
{
    if (acpi_poweroff() != 0)
        kprintf("poweroff: not supported by firmware\n");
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
    } else if (strcmp(cmd, "ls") == 0) {
        cmd_ls(arg);
    } else if (strcmp(cmd, "cat") == 0) {
        cmd_cat(arg);
    } else if (strcmp(cmd, "lspci") == 0) {
        cmd_lspci();
    } else if (strcmp(cmd, "lsusb") == 0) {
        cmd_lsusb();
    } else if (strcmp(cmd, "bt") == 0) {
        cmd_bt();
    } else if (strcmp(cmd, "btsdp") == 0) {
        cmd_btsdp();
    } else if (strcmp(cmd, "btrfcomm") == 0) {
        cmd_btrfcomm();
    } else if (strcmp(cmd, "net") == 0) {
        cmd_net();
    } else if (strcmp(cmd, "dhcp") == 0) {
        cmd_dhcp();
    } else if (strcmp(cmd, "ping") == 0) {
        cmd_ping(arg);
    } else if (strcmp(cmd, "dns") == 0) {
        cmd_dns(arg);
    } else if (strcmp(cmd, "lsblk") == 0) {
        cmd_lsblk();
    } else if (strcmp(cmd, "blkread") == 0) {
        cmd_blkread(arg);
    } else if (strcmp(cmd, "fatls") == 0) {
        cmd_fatls(arg);
    } else if (strcmp(cmd, "fatcat") == 0) {
        cmd_fatcat(arg);
    } else if (strcmp(cmd, "mkfs") == 0) {
        cmd_mkfs(arg);
    } else if (strcmp(cmd, "mount") == 0) {
        cmd_mount(arg);
    } else if (strcmp(cmd, "insmod") == 0) {
        if (!*arg) {
            kprintf("insmod: usage: insmod PATH\n");
        } else if (module_load(arg) != 0) {
            kprintf("insmod: %s: failed\n", arg);
        }
    } else if (strcmp(cmd, "rmmod") == 0) {
        if (!*arg) {
            kprintf("rmmod: usage: rmmod NAME\n");
        } else if (module_unload(arg) != 0) {
            kprintf("rmmod: %s: failed\n", arg);
        }
    } else if (strcmp(cmd, "lsmod") == 0) {
        module_list();
    } else if (dyn_cmd_find(cmd)) {
        dyn_cmd_find(cmd)->fn(arg);
    } else if (strcmp(cmd, "run") == 0) {
        cmd_run(arg);
    } else if (strcmp(cmd, "runuser") == 0) {
        cmd_runuser();
    } else if (strcmp(cmd, "runfault") == 0) {
        cmd_runfault();
    } else if (strcmp(cmd, "selftest") == 0) {
        selftest_run();
    } else if (strcmp(cmd, "acpi") == 0) {
        cmd_acpi();
    } else if (strcmp(cmd, "poweroff") == 0) {
        cmd_poweroff();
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
            if (c == 0x03) { /* Ctrl-C: discard the line and reprompt */
                kprintf("^C\n");
                len = 0;
                break;
            }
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
