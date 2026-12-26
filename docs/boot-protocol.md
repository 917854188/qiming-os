# QimingOS Boot Protocol

Status: **v1** (implemented by `boot/stage1.asm` and `boot/stage2.asm`).
Compatibility promise: fields of `boot_info` are only appended; existing
fields keep their offsets and meaning. ACPI/E820 entry format follows the
firmware (E820 as returned by INT 15h, AX=E820).

## Disk image layout (built by `tools/mkimage.py`)

| LBA | Size | Content |
|---|---|---|
| 0 | 512 B | stage1 boot sector (MBR signature `0xAA55`, no partition table) |
| 1 | 40 sectors | stage2 (must fit in 20 KiB; currently ~1 KiB) |
| 64 | 512 B | kernel boot header (`QMKB`) |
| 65 | `kernel_sectors` sectors | flat kernel image (`objcopy -O binary`) |

Kernel boot header (512-byte sector at LBA 64, little endian):

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | magic `0x424B4D51` ("QMKB") |
| 4 | 4 | version, currently `1` |
| 8 | 4 | `kernel_sectors`: kernel body size in 512-byte sectors (1..1024) |

## CD image layout (built by `tools/mkiso.py`)

`make iso` wraps the raw disk image in an ISO 9660 / El Torito CD image
(`build/qiming.iso`):

| CD sector (2048 B) | Contents |
|---|---|
| 0..15 | system area (zeros) |
| 16 | primary volume descriptor (`CD001`) |
| 17 | boot record volume descriptor ("EL TORITO SPECIFICATION") |
| 18 | volume descriptor set terminator |
| 19 | El Torito boot catalog |
| 20 | L path table |
| 21 | M path table |
| 22 | root directory (".", "..") |
| 23.. | boot image: the full raw disk image (`build/qiming.img`) |

The catalog has a single no-emulation (media type 0) initial entry with load
segment `0x07C0`, `sector_count` equal to the 512-byte sectors of the disk
image and load RBA 23. SeaBIOS rounds `sector_count` up to whole CD sectors and
loads the whole image at `0000:7C00`, then jumps to `0000:7C00`. It does **not**
register an INT 13h emulation drive for a no-emulation entry, so stage1 cannot
read the CD through INT 13h. Instead:

- stage1 probes INT 13h with a one-sector read of LBA 1 into `0x0700` and
  checks the stage2 magic there. When the probe fails or returns no data,
  stage1 validates the "QDS2" magic at `0x7E00` (stage2 as loaded by the BIOS),
  copies stage2 backwards (the ranges overlap) to `0xA000`, and sets the
  "QBDC" memory-boot marker (`0x43444251`) at `0x0700`.
- stage2 sees the marker and skips all INT 13h reads: the kernel header is
  already at `0x7C00 + 64*512 = 0xFC00` and the kernel body at `0xFE00`. In
  long mode it copies the body straight from `0xFE00` to `0x100000` (the
  ranges do not overlap) instead of from the `0x10000` bounce buffer.

A raw disk boot is unchanged (stage1 reads stage2 from LBA 1..40, clears the
marker, and stage2 reads the kernel from LBA 64/65 via INT 13h).

The kernel body is limited to `KERNEL_MAX_SECS` (1024 sectors, 512 KiB) by
the `0x10000` bounce buffer; the default image is ~196 KiB because the
embedded initrd is LZ4-compressed (`QILZ`, unpacked by `vfs_init()`). A
larger kernel would need chunked loading to high memory or a bigger bounce
window.

## Stage 1 (loaded by BIOS at `0000:7C00`)

- Preserves the BIOS boot drive (`DL`) and probes INT 13h with a one-sector
  read of LBA 1 into `0x0700`, checking that the stage2 magic ("QDS2",
  `0x32534451`) arrived. On success (raw disk) it clears the memory-boot marker
  at `0x0700`, reads stage2 (40 sectors, LBA 1) to linear `0xA000` using INT
  13h AH=42h, and jumps to `0A00:0004` with `DL` still holding the boot drive.
- If the probe fails or returns other data (El Torito no-emulation CD), it
  checks the "QDS2" magic at `0x7E00`, copies stage2 backwards (the ranges
  overlap) to `0xA000`, sets the "QBDC" memory-boot marker (`0x43444251`) at
  `0x0700` and jumps to `0A00:0004`.
- On failure (magic missing or disk error) it prints `QimingOS: stage1 could
  not load stage2` to VGA and halts.
- Stage 2 begins with the 4-byte "QDS2" magic; its entry point is `0xA000 +
  4`, i.e. `0A00:0004`.

## Stage 2 (linked at `0xA000`, entered in 16-bit real mode)

1. Copies `DL` to its own `boot_drive`, sets `SS:SP = 0000:8F00`, clears
   direction flag, enables A20 through port `0x92` bit 1.
2. Collects E820 entries (24 bytes each, max 64) at physical `0x8100`.
3. If `[0x0700]` holds the "QBDC" marker (CD memory boot), validates the kernel
   header at `0xFC00` and leaves the body at `0xFE00` (the `kernel_src`
   variable becomes `0xFE00`). Otherwise it reads the header (LBA 64) into
   `0x0500`, validates magic/version/size, and reads the body in 64-sector
   (32 KiB) chunks to the bounce buffer at `0x10000` (`kernel_src` = `0x10000`).
4. Writes `boot_info` at physical `0x8000`.
5. Builds page tables (below), enables PAE, `EFER.LME`, `PG`, and loads CS with
   a 64-bit descriptor.
6. In long mode: copies `kernel_size` bytes from `kernel_src` (`0x10000` for a
   disk boot, `0xFE00` for a CD memory boot) to physical `0x100000`, then jumps
   to `0xFFFFFFFF80100000`.

Low physical memory used by stage2:

| Range | Use |
|---|---|
| `0x0500`–`0x06FF` | boot header read buffer |
| `0x0700`–`0x07FF` | INT 13h probe scratch / CD memory-boot marker |
| `0x7E00`–`0xCE00` | stage2 as loaded by SeaBIOS from a CD boot image |
| `0xFC00` / `0xFE00` | kernel header / body on a CD memory boot |
| `0x1000`–`0x1FFF` | PML4 |
| `0x2000`–`0x2FFF` | PDPT identity view |
| `0x3000`–`0x3FFF` | PD identity view (512 × 2 MiB) |
| `0x4000`–`0x4FFF` | PDPT kernel view |
| `0x5000`–`0x5FFF` | PD physmap (512 × 2 MiB) |
| `0x7000`–`0x7FFF` | PD kernel window (512 × 2 MiB) |
| `0x8000`–`0x80FF` | `boot_info` |
| `0x8100`–`0x86FF` | E820 entries |
| `0x8F00` down | stage2 stack |
| `0xA000`–`0xFFFF` | stage2 code/data |
| `0x10000`–`0x8FFFF` | kernel bounce buffer (512 KiB max) |

Page-table mappings built by stage2 (all present, writable, user=0, 2 MiB pages):

- PML4[0] → PDPT identity → PD: virtual `0x0000000000000000`..`0x000000003FFFFFFF`
  maps physical `0`..`1 GiB` (identity).
- PML4[511] → PDPT kernel:
  - entry 510 → PD kernel: virtual `0xFFFFFFFF80000000`..`0xFFFFFFFFBFFFFFFF`
    maps physical `0`..`1 GiB` (kernel window; kernel image at phys `0x100000`
    is virtually `0xFFFFFFFF80100000`).
  - entry 511 → PD physmap: virtual `0xFFFFFFFFC0000000`..`0xFFFFFFFFFFFFFFFF`
    maps physical `0`..`1 GiB` (physmap).

## `boot_info` structure (physical `0x8000`, version 1, little endian)

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0 | 4 | `magic` | `0x31494251` ("QIB1") |
| 4 | 4 | `version` | `1` |
| 8 | 8 | `kernel_phys` | physical load address of the kernel (`0x100000`) |
| 16 | 8 | `kernel_size` | size of the kernel image in bytes (`kernel_sectors * 512`) |
| 24 | 8 | `kernel_entry` | virtual entry point (`0xFFFFFFFF80100000`) |
| 32 | 8 | `e820_addr` | physical address of the E820 array (`0x8100`) |
| 40 | 4 | `e820_count` | number of 24-byte E820 entries returned |
| 44 | 4 | `boot_drive` | BIOS drive number (`0x80` for first HDD) |
| 48.. | | reserved | must be zero; readers must ignore unknown trailing bytes |

E820 entry layout: `{ u64 base; u64 length; u32 type; u32 acpi_ext; }`
(type 1 = usable RAM; `acpi_ext` is bit 0 = ignore entry if set, per ACPI 3.0 —
kernel must treat entries with bit 0 set as unusable).

## Kernel entry state (at `0xFFFFFFFF80100000`)

- Long mode, 64-bit code segment (`CS=0x08`), flat data segments (`0x10`),
  paging enabled with the tables above (`CR3=0x1000`).
- Interrupts disabled (`IF=0`), `DF=0`; no TSS, no IDT yet.
- `RSP` is the physical `0x8F00` stack initially; `kernel/entry.asm` switches to
  its own `.bss` boot stack (32 KiB), zeroes `.bss`, and calls
  `kernel_main(boot_info)` with `RDI = physmap(0x8000)`.
- `boot_info` and E820 array remain intact at their physical addresses and are
  reachable through the physmap; low identity mapping and the kernel window are
  both present on entry.

## Bootloader implementers' checklist

A different bootloader is welcome (distributions may ship their own) as long as
it reaches the entry state above with a valid `boot_info` v1 at physical
`0x8000`. The kernel does not depend on stage1/stage2 beyond this contract.
Changes to this document require the two-approval RFC process.
