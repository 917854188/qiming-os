# QimingOS Architecture (as of v0.0, pre-release)

QimingOS is a small x86-64 operating system with its own kernel. This document
describes what exists today; planned work is marked *planned*.

## Boot chain

1. **stage1** (`boot/stage1.asm`, 512 bytes at LBA 0, loaded by the BIOS at
   `0x7C00`): sets up segments/stack and probes INT 13h with a one-sector
   read of LBA 1 into `0x0700` (checking the stage2 magic "QDS2"). On a raw
   disk it reads 40 sectors (LBA 1..40) to linear `0xA000` via INT 13h
   extensions (DAP). On an El Torito no-emulation CD (SeaBIOS loads the whole
   boot image at `0x7C00` without an INT 13h drive) it validates the "QDS2"
   magic at `0x7E00`, copies stage2 backwards (overlapping ranges) to
   `0xA000`, and sets a "QBDC" memory-boot marker at `0x0700`. It then
   far-jumps to `0x0A00:0x0004` (stage2 starts with the 4-byte magic).
2. **stage2** (`boot/stage2.asm`, linked `ORG 0xA000`): enables A20 via port
   `0x92`, collects an E820 map (max 64 entries at `0x8100`), and loads the
   kernel boot header and flat kernel body either from LBA 64/65 into a bounce
   buffer at `0x10000` (disk, `kernel_src = 0x10000`) or, in CD memory-boot
   mode, straight from the BIOS-loaded image at `0xFC00`/`0xFE00`
   (`kernel_src = 0xFE00`). It writes `boot_info` at `0x8000`, builds 4-level
   page tables, enters long mode, copies the kernel from `kernel_src` to
   physical `0x100000`, and jumps to `0xFFFFFFFF80100000`. Because the
   bounce buffer holds at most 512 KiB (`KERNEL_MAX_SECS`), the initrd is
   LZ4-compressed (`QILZ`); the default kernel image is ~196 KiB.
3. **kernel entry** (`kernel/entry.asm`): sets the kernel boot stack, zeroes
   `.bss`, passes the physical `boot_info` pointer through the physmap
   (`0xFFFFFFFFC0008000`) to `kernel_main`, which never returns.

See [boot-protocol.md](boot-protocol.md) for the exact contract.

## Virtual address space

| Range | Use |
|---|---|
| `0xFFFFFFFF80000000`–`0xFFFFFFFFBFFFFFFF` | kernel window, 2 MiB pages mapped to phys `0`–`1 GiB`; kernel linked at `0xFFFFFFFF80100000` (= phys `0x100000`) |
| `0xFFFFFFFFC0000000`–`0xFFFFFFFFFFFFFFFF` | low physmap, 2 MiB pages mapped to phys `0`–`1 GiB` |
| `0xFFFFFF8080000000`–`0xFFFFFF817FFFFFFF` | high physmap (PML4[511], PDPT[2..5]), up to 4 GiB of RAM mapped in 2 MiB pages at boot for physical memory above 1 GiB |
| low addresses `0`–`1 GiB` | identity map during boot only; removed by `paging_identity_drop()` once the kernel runs from the higher half |

Derived helpers live in `kernel/layout.h`: `phys_to_virt(pa)` uses the low
physmap for `pa < 1 GiB` and `PHYSMAP_HIGH_BASE + pa` for higher frames.
After the PMM has parsed E820, `paging_physmap_extend()` populates the high
window for every 1 GiB chunk up to the top of usable RAM (rounded up), so the
allocator can hand out frames above 1 GiB on machines with 2 GiB or more.
User mode uses one page table per process: the lower half maps the process's
ELF image (`0x400000`–`0x700000`) and its 16 KiB stack (`0x800000` down to
`0x7FC000`), while PML4 entries `256..511` are shared from the kernel PML4 so
the kernel remains mapped supervisor-only in the higher half. Kernel threads
run with the kernel PML4 (`sched` keeps the active CR3 per thread). `fork`
clones the user pages page by page into a new address space and copies the
parent's trap frame (`RAX = 0` in the child); `execve` builds a fresh address
space, loads the ELF, and lays out a fresh stack with `[argc][argv...][NULL]
[envp NULL]` and a 16-byte-aligned `RSP`. Page tables are freed when the
process is reaped or replaced by `execve`. Faults raised while executing in ring 3
(`#PF`, `#GP`, `#UD`, `#DE`, `#BP`, `#OF`) are mapped to POSIX signal numbers
by `user_fault_signal()` in `idt.c`: the kernel prints one diagnostic line,
kills only that process and records wait status `128 + signal` (the `runfault`
command ends with status 139 = SIGSEGV; the shell keeps running).

## Kernel subsystems

| Subsystem | Files | Notes |
|---|---|---|
| Console / serial / printf | `console.c`, `serial.c`, `input.c`, `printf.c` | COM1 (115200 8N1, 16-byte RX FIFO with a 1-byte trigger) + VGA text mode output; 8 KiB kernel log ring buffer (`dmesg`); receive is interrupt driven on IRQ4 (`serial_irq_handler` drains the FIFO into the 256-byte input ring shared with the keyboard) with a polling fallback used inside syscalls; `kprintf`/`panic` |
| CPU / GDT | `cpu.c` | GDT + flat segments + TSS with IST for double faults; ring 3 segments (`0x1B` data, `0x23` code) and per-CPU `cpu_kstack_top` for `TSS.rsp0` |
| Interrupts | `idt.c`, `interrupts.asm`, `pic.c` | IDT, exception handlers (full register/RIP/CR2 dump), IRQ dispatch, 8259 PIC remap |
| Timer | `pit.c` | PIT at ~100 Hz, tick counter |
| Input | `keyboard.c`, `input.c` | PS/2 keyboard scancode set 1 decoder, ring buffer, line editing; Ctrl-C (`0x03`) in console reads echoes `^C`, queues `SIGINT` on the reading process and returns `-EINTR`; Ctrl-Z (`0x1a`) echoes `^Z`, queues `SIGTSTP` and returns `-EINTR`; a USB HID boot keyboard feeds the same ring through `input_push` from `usb_poll` |
| Physical memory | `pmm.c` | bitmap allocator over E820 usable RAM up to 4 GiB; reserves kernel/boot regions; below-limit and above-minimum allocation helpers |
| Virtual memory | `paging.c` | walks the boot page tables; dynamic high physmap extension; map/unmap/inspect, 4 KiB pages in the low arena |
| Heap | `kheap.c` | free-list allocator on top of PMM, magic/range/overflow checks, `kheap_validate()`, `kheap_largest_free()` |
| Scheduler | `sched.c` | round-robin preemption and timer sleep/wake (`sched_sleep_ms`); threads may be kernel threads or user processes (`sched_create_user`, `sched_clone_user`) and carry their own page table (`sched_set_user_cr3`); `MAX_THREADS = 16`; `spinlock.h` atomics; `threads`, `demo`, `sleep` commands |
| Processes / ELF | `proc.c`, `elf.c` | process table (16 named slots, parent pid), `proc_fork`, `proc_execve` (path + `argv` from user space), `proc_wait4`, `proc_spawn_path`/`proc_spawn_path_argv` (ELF from the ramfs, optional `argv`), `proc_spawn_init` (boot `/sbin/init` as pid 1), `proc_spawn_fault`, `proc_wait`, `proc_exit_current`, per-process page tables with `copy_from_user`/`copy_to_user`, per-process file descriptor table (16 fds, `struct qk_file` with node/pipe/console/sock/flags/offset, `proc_fd_*`, `proc_fd_alloc_pipe`, `proc_fd_alloc_sock`, `proc_dup2`; socket references are retained by `fork`/`dup2` and released by `close` and process exit; fd 0/1/2 start as console descriptors and may be redirected with `dup2`; pipe references are retained by `fork`/`dup2` and released by `close` and process exit), per-process credentials (`uid`/`gid`: inherited by `fork` and `execve`, set to 0:0 for kernel-started processes, set-user-ID/set-group-ID program bits apply on `execve`; `proc_current_uid`/`proc_current_gid` and `proc_set_uid`/`proc_set_gid`), pending signal mask (`pending_signals` bitmask; `proc_kill` queues kill(2) signals; `proc_check_signals(trap_frame_t *tf)` runs on return to ring 3 and on every timer tick of a ring-3 process: `SIG_IGN` and default `SIGCHLD` are dropped, a default action terminates the process with wait status `128 + sig` and logs `[signal] ... killed by signal`, and a handler installed with `proc_sigaction` (per-process `sig_handlers[32]`, `sig_frame`) gets a `struct sigframe` (21 saved registers), a 9-byte `mov $31,%rax; syscall` trampoline and a return slot pushed on the user stack, with `RIP`/`RDI`/`RSP` rewritten; `proc_sigreturn(tf)` restores the frame including `RAX`, so an interrupted `read` returns `-EINTR`; only one handler frame is active at a time, handlers survive `fork`, reset on `execve`, and kernel faults from ring 3 always use the default action; `SIGCHLD` is posted to the parent on exit; job control (`SIGCONT`/`SIGSTOP`/`SIGTSTP`, `stopped`/`stop_signal`/`stop_report`/`cont_report`, `term_signal`): default `SIGSTOP`/`SIGTSTP` stops the process (parked in `sched_sleep_ticks(1)` until `SIGCONT` or `SIGKILL`; `SIGSTOP` cannot be caught), `SIGCONT` clears pending stop signals and marks `cont_report`, `proc_wait4(pid, &raw, options)` honours `QK_WNOHANG`/`QK_WUNTRACED`/`QK_WCONTINUED` (stopped `(signal<<8)|0x7f`, continued `0xffff`, stopped/continued children are not reaped), `proc_exit_signal(sig)` records the terminating signal for `wait4` while the shell status stays `128 + sig`, and a child whose parent is gone is reaped immediately by `reap_proc_slot`) and current directory (`proc_cwd`/`proc_set_cwd`, inherited by `fork`), static ELF64 loader, embedded `/sbin/init` (`user/init.c`), `/bin/sigtest` (`user/sigtest.c`), `/bin/heaptest` (`user/heaptest.c`), `/bin/sighandler` (`user/sighandler.c`, signal handler and Ctrl-C checks), `/bin/jobtest` (`user/jobtest.c`, stopping-signal and `wait4` option checks), `/bin/socktest` (`user/socktest.c`, socket-layer checks), `/bin/permtest` (`user/permtest.c`, permission checks), `/bin/hello` (`user/hello.c`) and crash demo (`user/fault.c`), all embedded by `kernel/userprog.asm`; the process heap and anonymous mappings (`brk_start`/`brk_cur`, `struct qk_vma vmas[32]`, `proc_brk` (heap `[elf_image_end, 0x7FC000)`, zero-filled growth, shrink frees frames), `proc_mmap`/`proc_munmap` (anonymous private mappings in `0x10000000..0x20000000`, first-fit or `MAP_FIXED`, 256 MiB limit), `elf_image_end`, copied on `fork`, reset by `execve`; `init` now also runs a pipe demo: `fork` + `dup2` of the write end + `execve("/bin/echo")`, parent reads `hello via pipe` from the read end |
| Pipes | `pipe.c`, `pipe.h` | 16 kernel pipe objects, each a 4 KiB ring buffer with reader/writer counts; `pipe_create`, `pipe_retain_read/write`, `pipe_release_read/write`, `pipe_read_buf` (yields while empty and writers exist, returns 0 at EOF), `pipe_write_buf` (yields while full, returns `-EPIPE` when no readers remain); freed when both counts drop to zero |
| VFS / ramfs / QFS | `vfs.c`, `vfs.h`, `qfs.c`, `qfs.h`, `tools/mkinitrd.py`, `tools/mkfs.py` | VFS front-end with three node kinds (`VFS_TYPE_FILE`, `VFS_TYPE_DIR`, `VFS_TYPE_DEV`) and three backends selected per node (`VFS_BACKEND_RAM`, `VFS_BACKEND_QFS`, `VFS_BACKEND_DEV`). Each node carries a 12-bit mode (`0755` directories, `0644` files, `0666` device nodes; initrd `/bin` and `/sbin` files are `0755` and `/bin/su` is `04755` root) and `uid`/`gid` owner (root `0:0`); `vfs_access_node`/`vfs_access_from`/`vfs_parent_access_from` check owner/group/other bits with a root bypass, and `vfs_set_attr`/`vfs_chmod_from`/`vfs_chown_from` update mode/owner (QFS1 updates go through `qfs_file_set_attr` with table rollback). **ramfs** is mounted at `/` from an embedded initrd (`initrd_start`..`initrd_end`): archive format **QIR1** (`"QIR1"`, `u32 version=1`, `u32 entry_count`, entries of `u32 name_len`, `u32 data_len`, path, data; directories are implicit in names). Supports lookup (`vfs_lookup`, `vfs_lookup_from`), create file, read, write (offset/extend), `mkdir` (`vfs_mkdir_from`, ramfs only, `-EROFS` on QFS), `unlink` (`vfs_unlink_from`, device nodes `-EPERM`), `rename` (`vfs_rename_from` + `qfs_file_rename`, files only, an existing destination file is replaced, cross-backend moves return `-EXDEV`), directory enumeration; limits: 64 files, 64 KiB per file. **QFS1** lives on the second IDE disk (`ata1`, `build/data.img`, 512 KiB data area): LBA 0 superblock (`"QFS1"`, version 1, 512-byte blocks, 64-entry table at LBA 1, data from LBA 9), 64-byte entries (`name`, size, start block, block count, used, `mode`, `uid`, `gid`, `pad` and 8 reserved bytes; an entry with `mode==0` reads as `0644`/`0:0`), `tools/mkfs.py` builds the image, `qfs_init` validates and mounts it at `/disk` during boot (`vfs_ensure_dir` + `vfs_add_file`), and writes go back through `qfs_file_store()` → `blk_write()`/`ata_write()` + flush. `vfs_dev_init()` creates the `/dev` character-device nodes (see the Devices row). `make` packs `build/initrd/root` into `build/initrd.img`; the embedded programs give `/sbin/init`, `/bin/hello`, `/bin/sigtest`, `/bin/heaptest`, `/bin/devtest`, `/bin/sighandler`, `/bin/jobtest`, `/bin/socktest`, `/bin/permtest`, `/etc/hosts`, `/etc/motd`, `/etc/passwd`, `/lib/modules/hello.ko` (the example loadable module), and a sibling checkout of `qiming-userland` (`USERLAND_DIR`, default `../qiming-userland`) adds `/bin/sh`, `/bin/echo`, `/bin/cat`, `/bin/ls`, `/bin/rm`, `/bin/mkdir`, `/bin/kill`, `/bin/cp`, `/bin/touch`, `/bin/head`, `/bin/tail`, `/bin/wc`, `/bin/grep`, `/bin/sleep`, `/bin/qpm`, `/bin/mv`, `/bin/uname`, `/bin/wget`, `/bin/tcpserv`, `/bin/id`, `/bin/chmod`, `/bin/chown` and `/bin/su`; the initrd also carries the demo repository `/repo` (`index.json` and `pool/hello/hello-1.0.0-x86_64.qpk`, built by `tools/mkpkg.py`) (38 files total in the initrd; 15 files without userland); `qfs.c` rolls back the in-memory table when a table write fails. The initrd may also be LZ4-compressed: `tools/mkinitrd.py` wraps the QIR1 archive in a `QILZ` header (`u32 unpacked_len`, `u32 compressed_len`, raw LZ4 block); `vfs_init()` detects the magic, unpacks into a heap buffer (`lz4_block_decode`, 4 MiB cap), parses the archive with `initrd_parse()` and frees the buffer |
| Devices | `vfs.c` (`vfs_dev_init`), `syscall.c` | `/dev` holds `VFS_TYPE_DEV` nodes with a `dev` id: `/dev/null` (`VFS_DEV_NULL`: writes discarded, reads return 0), `/dev/zero` (`VFS_DEV_ZERO`: reads return zero bytes, writes discarded), `/dev/console`, `/dev/tty`, `/dev/tty0`, `/dev/ttyS0`, `/dev/kbd0` (console aliases routed to the serial console through `console_write_user`/`console_read_user`), and `/dev/mem` (`VFS_DEV_MEM`: reads/writes return `-EPERM`). Device nodes report `S_IFCHR` (`stat`/`fstat`), `DT_CHR` (`getdents64`), honour the open access mode (`-EBADF`), return `-ESPIPE` from `lseek` and `-EPERM` from `unlink`; `ioctl(fd, TIOCGWINSZ, &ws)` on the console or `/dev/tty` returns `struct qk_winsize { ws_row=25, ws_col=80, ws_xpixel=0, ws_ypixel=0 }`, everything else returns `-ENOTTY` |
| Modules | `module.c`, `module.h`, `include/qiming/module.h`, `kernel/modules/hello.c` | runtime loader for ELF64 relocatable objects (`ET_REL`, `EM_X86_64`) from the ramfs: `module_load(path)` copies the `SHF_ALLOC` sections into an aligned heap image (`MODULE_MAX_SECTIONS = 64`, image up to 512 KiB, file up to 256 KiB, `MODULE_MAX = 8`), resolves undefined symbols against the exported table (`kprintf`, `kmalloc`, `kfree`, `memset`, `memcpy`, `strcmp`, `shell_register_command`, `shell_unregister_command`, `sched_sleep_ms`), applies the `SHT_RELA` relocations `R_X86_64_NONE/64/PC32/PLT32/32/32S` (unresolved symbols and unknown relocation types are reported and the module rejected), calls `qiming_module_init()` and runs `qiming_module_exit()` on `module_unload(name)`; `module_list` backs `lsmod`; modules register shell commands through the dynamic command table (`shell_register_command`, `shell_unregister_command`, `DYN_CMD_MAX = 8`, listed by `help`); the example `/lib/modules/hello.ko` registers `hello [ARG]` and prints `[hello.ko] init`/`[hello.ko] exit` |
| Networking | `pci.c`, `pci.h`, `net.c`, `net.h`, `dns.c` | CF8/CFC PCI configuration access (`pci_read32`/`pci_write32`, `pci_read16`/`pci_write16`, `pci_find(vendor, device, &bus, &dev, &fn)` scanning bus 0..7, `pci_class_name`, `pci_list`); polled e1000/e1000e driver (`e1000_init` finds `8086:100e` (82540EM) or `8086:10d3` (82574L, `e1000e`), enables bus mastering, maps BAR0 at the shared high-half window `PCI_MMIO_BASE = 0xFFFFFF8200000000` with `PTE_PCD`/`PTE_PWT` via `paging_map`, which accepts supervisor high-half addresses, reads the MAC from the EEPROM on e1000 or from RAL/RAH on e1000e (each falling back to the other), allocates 8-entry RX/TX descriptor rings and buffers, enables RX/TX with `RCTL`/`TCTL`/`TIPG`) and a polled RTL8139 driver (`rtl8139_init` finds `10ec:8139`, uses the I/O BAR, reads the station-address MAC registers, allocates an 8 KiB RX ring and four TX buffers, programs `RBSTART`/`CAPR`/`IMR`/`ISR`/`RCR`/`TCR` and enables RX/TX; TX hands a descriptor to the NIC by clearing the OWN bit and waits for it to return, RX parses the 4-byte status/length headers and advances CAPR, which is 16 bytes behind the read pointer) and a legacy virtio-pci virtio-net driver (`virtio_net_init` finds `1af4:1000`, maps the I/O BAR, negotiates `VIRTIO_NET_F_MAC` (bit 5), sets up queue 0 (RX) and queue 1 (TX) with their 16-byte descriptors, available and used rings (two 256-entry queues, 4 KiB aligned) plus eight 2048-byte buffers per direction, sets status ACK|DRIVER|DRIVER_OK, reads the MAC from config offset 0x14; RX entries carry the 10-byte `virtio_net_hdr` + frame, TX posts a single descriptor with a zeroed 10-byte header, kicks queue 1 and waits on the used index; `virtio_rx_frame` pops used entries and returns descriptors to the available ring, `nic_rx_frame`/`nic_tx_frame` dispatch on `NIC_VIRTIO_NET`); `net_init` tries e1000/e1000e, RTL8139 and then virtio-net, `nic_rx_frame`/`nic_tx_frame` dispatch on the active NIC (`g_nic_kind`) and `net_status` prints its name; frames are copied through physical frames (`phys_to_virt`, TX buffers carry their physical address; `tx_used[]` tracks used descriptors so rings can be reused); ARP with an 8-entry cache (`arp_resolve` 2 s timeout, `net_arp_resolve`/`net_arp_lookup`), IPv4 header checksum (`ip_checksum_pseudo`), ICMP echo request/reply (`id 0x5149`, 56 data bytes), DHCP client (`g_dhcp_xid`, DISCOVER/OFFER/REQUEST/ACK, options 1/3/6/53/54, broadcast flagged, 3 attempts) storing the lease in `g_ip`/`g_netmask`/`g_gateway`/`g_dns`; IPv4 protocol 6/17 dispatch to `sock_tcp_input`/`sock_udp_input`; exported `net_ready`/`net_my_ip`/`net_poll`/`net_udp_send`/`net_tcp_send` for the socket layer; `net_status` backs `net`, `net_dhcp` backs `dhcp`, `net_ping_cmd` backs `ping IP [COUNT]` (count 1..5, 1 s per reply); `lspci` lists the PCI devices; host-name resolution in `dns.c` (`net_dns_resolve`: `/etc/hosts`, dotted-quad literals, UDP A queries to `g_dns` with 3 attempts 700 ms apart, response parser with name compression and CNAME-safe answer walking; `dns_udp_input`, `net_dns_server`/`net_next_hop` on-link versus gateway routing used by the UDP/TCP senders and `ping`); `gethostbyname` syscall 39; `net_dns_cmd` backs `dns HOSTNAME` |
| Sockets | `sock.c`, `sock.h`, `proc.c`, `syscall.c`, `net.c` | AF_INET socket layer: up to 16 sockets (`SOCK_MAX`), descriptors store a `sock` pointer with a reference count (retained across `dup2`/`fork`, released when the last descriptor closes); `proc_fd_alloc_sock()` allocates a descriptor; `read`/`write` route to a socket, `fstat` reports `S_IFSOCK`, `lseek` returns `-ESPIPE`. **UDP** (`SOCK_DGRAM`): `bind` (port 0 auto-binds 49152+, conflicts `-EADDRINUSE`), `connect`/`sendto` (datagrams up to 1472 bytes via `net_udp_send`), blocking `recvfrom` over a 4-entry receive queue. **TCP** (`SOCK_STREAM`): states `CLOSED`/`SYN_SENT`/`ESTABLISHED`/`CLOSE_WAIT`/`ERROR`/`LISTEN`, SYN retried 4 times 500 ms apart (`-ETIMEDOUT`; RST gives `-ECONNREFUSED`), stop-and-wait send (MSS 1400, 4 retries of 500 ms), in-order receive into an 8 KiB buffer with ACKs, FIN ending the stream (`read` returns 0), RST reported as `-ECONNRESET`; **TCP server**: `listen(fd, backlog)` (syscall 40, backlog clamped to 1..8, `LISTEN` state), `accept(fd, addr, addrlen)` (syscall 41, blocks up to 15 s polling the NIC, returns a new descriptor for a child connection created by an incoming SYN — a child carries `parent`/`accepted_pending`, replies `SYN|ACK` and then behaves as a connected stream; closing a listener drops unaccepted children and detaches accepted ones); a read on a listener returns `-ENOTCONN` |
| Permissions | `vfs.c`, `qfs.c`, `proc.c`, `syscall.c` | multi-user credentials: every process has `uid`/`gid` (0:0 for kernel-started processes, inherited by `fork` and `execve`; set-user-ID `04000`/set-group-ID `02000` program bits apply on `execve`, so `/bin/su` (04755 root) switches to the target user from `/etc/passwd`); access checks (`vfs_access_node`, `VFS_ACCESS_R/W/X`) use owner/group/other mode bits with a root bypass for `open`/`openat` (`O_CREAT`/`O_TRUNC` need write on the parent and new files take the caller's owner), `execve` (`x`), `chdir` (search), `getdents64` (read), `mkdir`/`unlink`/`rename` (write+search on the parent); syscalls 42 `getuid`, 43 `getgid`, 44 `setuid`, 45 `setgid` (root switches freely, other users only keep their current id), 46 `chmod` (owner or root), 47 `chown` (root only, `-1` keeps a field); `/etc/passwd` packs `root` (0:0) and `user` (1000:1000); `stat`/`fstat` report `st_uid`, `st_gid` and mode; the embedded `/bin/permtest` and userland `id`/`chmod`/`chown`/`su` exercise the model |
| USB | `usb.c`, `usbmsd.c`, `usb.h`, `pci.c`, `pit.c`, `input.c` | UHCI host controller driver (Intel PIIX3 `8086:7020`, I/O BAR from PCI config offset `0x20`): PCI bus mastering, legacy keyboard/mouse SMM emulation disabled (config `0xC0`), a 4 KiB frame list from the PMM with one control queue head chained to a periodic queue head for interrupt transfers and transfer descriptors using DMA pages; control transfers (SETUP/DATA0/DATA1/STATUS, retries with `TD_ERR`, `TD_NAK`/`TD_STALL` completion), device addresses 1..127, up to 8 devices; `usb_enumerate` reads the 8-byte device descriptor, assigns an address, reads the full device/configuration descriptors and UTF-16LE string descriptors, and handles hubs (class 9: port power, class GET_STATUS with `bmRequestType 0xA3`, reset, recursive enumeration on downstream ports up to depth 2, hub descriptor with an 8-port fallback) so QEMU's automatic root hub and the mouse behind it are found; the first HID boot keyboard (`03/01/01`) gets an interrupt-IN TD on the periodic QH and `usb_poll` (called from the PIT tick) decodes the 8-byte boot report with the US shift map and pushes new presses into the input ring via `input_push`; `usb_init` runs after interrupts are enabled and before `/sbin/init`; boot prints `[ ok ] usb: UHCI at 00:01.2, io ..., 2 port(s), 3 device(s)` and a `[ ok ] usb: <loc> addr N vvvv:pppp NAME [cc/ss/pp]` line per device; `lsusb` lists the devices; mass-storage interfaces (`08/06/50`) are handed to `usbmsd.c`, which attaches the disk as block device `usb0` (`[ ok ] usb-msd: usb0: <product> (<n> sectors)`) |
| Bluetooth | `bt.c`, `bt.h`, `usb.c`, `shell.c` | Bluetooth host stack: transport interface (`bt_register_transport` with `send`/`pump` callbacks; `bt_rx_hci` feeds events and ACL data), HCI command/event handling (`bt_hci_cmd`: reset, read local version, read buffer size, set event mask, write scan enable; command/event flow control), L2CAP (fixed signalling channel 0x0001 with connection/configuration/disconnection, dynamic channels 0x0040+, up to 6 channels, 1024-byte PDU, segmentation and re-assembly, `bt_l2_send`), an SDP client and server (service search and attribute request encoding/parsing) and RFCOMM (SABM/UA/DM, multiplexer DLCI 0 and DLCI 2 for channel 1, MSC, UIH data frames, `bt_rfcomm_write`); `bt_init` registers a virtual HCI controller with a simulated peer (BD_ADDR `02:51:49:00:00:01`, Serial Port service 0x1101 at record handle 0x00010000 named `QimingOS RFCOMM`, RFCOMM echo), `bt_poll` drains the transport; `usb.c` detects USB Bluetooth primary controllers (class `E0/01/01`), records the interrupt-IN and bulk IN/OUT endpoints and registers the "USB HCI" transport (`usb_bt_send`/`usb_bt_pump`); the `bt`, `btsdp` and `btrfcomm` shell commands report status, run an SDP search and echo over RFCOMM |
| Block layer | `blk.c`, `blk.h`, `ata.c`, `ahci.c`, `ahci.h`, `nvme.c`, `nvme.h`, `tools/mkfs.py` | device registry (`blk_register`/`blk_get`/`blk_find`/`blk_device_count`), `blk_read`/`blk_write` with sector bounds checks; 64 KiB `ram0` ramdisk (128 sectors) for tests, and primary-master ATA PIO drivers `ata0` (boot image; LBA 28-bit reads in selftest/`blkread`) and `ata1` (QFS data disk, writes + `FLUSH CACHE`); `ata_rw` delays 400 ns via the alternate status port after each command, waits for BSY after each sector, retries with a soft reset and retries `FLUSH CACHE`; an AHCI (SATA) driver in `ahci.c` finds the controller through `pci_find_class(0x01, 0x06, 0x01)`, maps the 4 KiB ABAR at `AHCI_MMIO_BASE` (the shared high-half window after the 32 KiB PCI MMIO area), sets `GHC.AE`, brings each port with a present device (`PxSSTS.DET == 3`) out of reset, allocates one page for the command list/FIS/command table, IDENTIFYs the disk (`0xEC`: model and 48-bit LBA sector count) and registers it as `ahci0`..`ahci5`; data commands use `READ DMA EXT` (`0x25`), `WRITE DMA EXT` (`0x35`) and `FLUSH CACHE EXT` (`0xEA`) through command slot 0, one PRDT entry and a shared 4 KiB DMA buffer (up to 8 sectors per command, chunked for larger I/O, interrupts masked while a command is polled); a USB mass-storage driver in `usbmsd.c` speaks Bulk-Only Transport (CBW/CSW) with the SCSI transparent command set over the UHCI bulk endpoints (`TEST UNIT READY`, `INQUIRY`, `READ CAPACITY (10)`, `READ`/`WRITE (10)`, `SYNCHRONIZE CACHE (10)`), one 512-byte sector per command, registering the disk as `usb0` and mounting it at `/disk` when no QFS1 volume is mounted yet; `usb_bulk_transfer` in `usb.c` chains up to eight max-packet TDs on the shared control queue head and polls them without relying on timer interrupts; an NVMe driver in `nvme.c` finds the controller with `pci_find_class(0x01, 0x08, 0x02)`, maps its 16 KiB BAR0 at `NVME_MMIO_BASE` (the shared high-half window after the AHCI ABAR), resets and enables the controller (`CC.EN`, 64-byte submission / 16-byte completion entries), programs the 8-entry admin queues (`AQA`/`ASQ`/`ACQ`), runs `Identify` controller and namespace 1 (serial, model, `NSZE`, 512-byte LBA format), creates the 8-entry I/O CQ/SQ and registers namespace 1 as `nvme0`; NVM Read/Write/Flush move one 512-byte sector per command through a page-aligned PRP1 buffer, poll the completion phase tag and ring the CQ/SQ doorbells, and writes end with a Flush; `make` builds `build/data.img` and `make run` attaches it as the second IDE drive |
| Syscalls / user mode | `syscall.c`, `sysentry.asm` | `syscall`/`sysret` MSRs, entry trampoline saving the trap frame on the process kernel stack and returning with `iretq`; implemented: `read`, `write`, `open`, `close`, `stat`, `fstat`, `lseek`, `openat`, `getcwd`, `chdir`, `fchdir`, `getdents64`, `mkdir`, `unlink`, `rename`, `uname`, `exit`, `getpid`, `nanosleep`, `sched_yield`, `fork`, `execve`, `wait4`, `waitpid`, `kill`, `gettimeofday`, `pipe`, `dup2`, `brk`, `mmap`, `munmap`, `ioctl`, `sigaction`, `sigreturn`, `socket`, `bind`, `connect`, `sendto`, `recvfrom`, `listen`, `accept`, `getuid`, `getgid`, `setuid`, `setgid`, `chmod`, `chown`; up to six arguments (`RDI`, `RSI`, `RDX`, `R10`, `R8`, `R9`); `read`/`write` dispatch on the descriptor kind (console, device, file, pipe, socket); signal delivery (`kill` → `pending_signals`, `sigaction` installs `SIG_DFL`/`SIG_IGN`/a user handler for signals 1..31 except `SIGKILL` and `SIGSTOP`, `sigreturn` restores the interrupted context; `wait4` accepts `WNOHANG`/`WUNTRACED`/`WCONTINUED` and encodes exits, signals, stops and continues in POSIX wait status; Ctrl-Z in console reads queues `SIGTSTP` and returns `-EINTR`) is checked on return to ring 3 and on the timer tick; `mmap` accepts only anonymous private mappings (`fd=-1`, `offset=0`, `MAP_FIXED` optional); others return `-ENOSYS` |
| Shell / self-test | `main.c`, `selftest.c` | serial command shell (`about`, `help`, `dmesg`, `ls`, `cat`, `lsblk`, `blkread`, `lspci`, `net`, `dhcp`, `dns`, `ping`, `lsusb`, `bt`, `btsdp`, `btrfcomm`, `mkfs`, `mount`, `mem`, `e820`, `uptime`, `sleep`, `echo`, `threads`, `demo`, `selftest`, `run`, `runuser`, `runfault`, `insmod`, `rmmod`, `lsmod`, `fault`, `panic`, plus the dynamic module commands such as `hello`); Ctrl-C discards the current input line and reprompts; `run PATH [ARGS...]` starts an ELF from the VFS with an `argv` and waits for it; the kernel starts `/sbin/init` as pid 1 and waits for it (`proc_wait`) before the shell starts; `selftest` runs 16 in-kernel checks at 2 GiB |
| Panic | `panic.c` | prints message (or full exception frame) and halts |

## Planned work (not in tree yet)

- The rest of the ABI table beyond the current subset: nested signals,
  `SA_RESTART`, `SA_NOCLDSTOP`, other signal delivery points (page faults),
  process groups and sessions, file-backed `mmap`; dynamic linking.
- Filesystems beyond the ramfs and the single QFS1 `/disk` mount: multiple
  mount points, subdirectories on disk, FAT32.
- Real device drivers behind `/dev`: `/dev/mem` access (currently
  `-EPERM`), keyboard and TTY input paths, other `ioctl` requests.
- More userland in `qiming-userland`: the shell running as pid 1 in ring 3
  instead of the kernel shell, utilities (`mv`, `ln`), an editor.
- Kernel modules deeper features (module dependencies, parameters, versioning),
  SMP, GATT and real Bluetooth hardware validation,
  interrupt-driven RX and other PCI devices.

## Build

`Makefile` builds `build/kernel.elf` / `kernel.bin` with freestanding C11 flags
(`-mcmodel=kernel -mno-red-zone -mno-sse -mno-80387`, no stack protector),
links at `0xFFFFFFFF80100000` (`kernel/linker.ld`), and `tools/mkimage.py`
assembles the boot disk image. `make iso` runs `tools/mkiso.py` to wrap the
disk image in an El Torito CD image (`build/qiming.iso`; `make img` is an
alias for `make image`). `tools/mkfs.py` builds the QFS1 data disk
(`build/data.img`); `make run` attaches it as the second IDE drive. It also
builds the embedded ring-3 programs (`build/user/init.elf`,
`build/user/hello.elf`, `build/user/sigtest.elf`, `build/user/heaptest.elf`,
`build/user/devtest.elf`, `build/user/sighandler.elf`,
`build/user/jobtest.elf`, `build/user/socktest.elf`,
`build/user/permtest.elf`, `build/user/fault.elf`), the example loadable
kernel module `build/modules/hello.ko` (compiled from `kernel/modules/hello.c`
with the kernel's freestanding flags and `-Iinclude`, packed as
`/lib/modules/hello.ko`),
builds the sibling
`qiming-userland` checkout when present (`$(USERLAND_DIR)`, default
`../qiming-userland`; `/bin/sh`, `/bin/echo`, `/bin/cat`, `/bin/ls`,
`/bin/rm`, `/bin/mkdir`, `/bin/kill`, `/bin/cp`, `/bin/touch`, `/bin/head`,
`/bin/tail`, `/bin/wc`, `/bin/grep`, `/bin/sleep`, `/bin/qpm`, `/bin/mv`,
`/bin/uname`, `/bin/wget`, `/bin/tcpserv`, `/bin/id`, `/bin/chmod`,
`/bin/chown` and `/bin/su`; `sh` supports `;`
sequences, pipelines `a | b | c`
up to four stages, `<`/`>`/`>>` redirections, quoting and job control
(`&`, `jobs`, `fg`, `bg`)), `tools/mkpkg.py`
builds the demo repository `/repo` that is packed into the initrd, packs the
ramfs image with `tools/mkinitrd.py` (QIR1 wrapped in an LZ4-compressed
`QILZ` archive, or plain QIR1 if compression does not help) and embeds the
ELFs and the initrd in the kernel via `kernel/userprog.asm`
(`initrd_start`/`initrd_end`).
`Kconfig` and `scripts/kconfig.py` drive an optional `.config` (see
[docs/kconfig.md](docs/kconfig.md)): `make defconfig`, `make oldconfig`,
`make menuconfig` and `make mrproper`; the generated `build/config.mk` and
`build/autoconf.h` gate `CONFIG_USERLAND` (userland programs in the initrd),
`CONFIG_DEMO_REPO` (the `/repo` demo), `CONFIG_EMBEDDED_TESTS` (the seven
ring-3 self-tests), `CONFIG_DEV` (`vfs_dev_init()`) and `CONFIG_QFS`
(`qfs_init()`). Defaults leave the default build unchanged (38 files); a
tiny `.config` with all symbols off yields 6 initrd files and a ~140 KB
kernel. `INITRD_OVERLAY` (optional directory tree) is merged into the initrd
at pack time by `tools/mkinitrd.py` (overlay files replace root files) and
`kernel/userprog.asm` receives the initrd/fault-demo paths through
`-DINITRD_PATH`/`-DFAULT_PATH`, so custom `BUILD=...` directories embed
their own files. `distro/minimal/build.sh` uses both for an out-of-tree
distro build (own Kconfig-style `config`, overlay `/etc/motd` +
`/etc/os-release`, a `welcome` package built with `tools/mkpkg.py` into
`/repo`, ISO output, `manifest.txt`, `SHA256SUMS` and a QEMU smoke test;
the distro initrd has 32 files and the recipe is documented in
`distro/minimal/README.md`). `make release` runs `tools/mkrelease.sh`: it
builds the default configuration out-of-tree, copies versioned images, writes
reproducible source tarballs (`git archive` or a zero-timestamp tar), the
userland binary tarball and release notes, smoke-boots the ISO, and emits
`SHA256SUMS` (plus `SHA256SUMS.asc` when `SIGN_KEY` is set); the `v*` tag
`.github/workflows/release.yml` publishes the set as a GitHub Release (see
`docs/release.md`).
`scripts/test.py` boots the images headless in QEMU and drives the serial
shell; it copies `build/data.img` to a temporary file and attaches it as the
second disk, then reboots a second session on the same copy to verify
persistence. Further sessions boot with `-device rtl8139` (M5 slice 5.7), with the
copied QFS1 disk behind `-device ich9-ahci -device ide-hd` (M5 slice 5.8)
with a copy of the QFS1 disk behind `-device usb-storage` (M5 slice
5.9), with `-device e1000e` (M5 slice 5.10), with the QFS1 disk behind
`-device nvme -device nvme-ns` (M5 slice 6.0) and with `-device
virtio-net-pci` (M5 slice 6.2).
