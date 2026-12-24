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

## Stage 1 (loaded by BIOS at `0000:7C00`)

- Preserves the BIOS boot drive (`DL`), reads stage2 (40 sectors, LBA 1) to
  linear `0xA000` using INT 13h AH=42h, then jumps to `0A00:0000` with `DL`
  still holding the boot drive.
- On disk error prints `QimingOS: stage1 could not load stage2` to VGA and halts.

## Stage 2 (linked at `0xA000`, entered in 16-bit real mode)

1. Copies `DL` to its own `boot_drive`, sets `SS:SP = 0000:8F00`, clears
   direction flag, enables A20 through port `0x92` bit 1.
2. Collects E820 entries (24 bytes each, max 64) at physical `0x8100`.
3. Reads header (LBA 64) into `0x0500`, validates magic/version/size, then reads
   the body in 64-sector (32 KiB) chunks to the bounce buffer at `0x10000`.
4. Writes `boot_info` at physical `0x8000`.
5. Builds page tables (below), enables PAE, `EFER.LME`, `PG`, and loads CS with
   a 64-bit descriptor.
6. In long mode: copies `kernel_size` bytes from `0x10000` to physical
   `0x100000`, then jumps to `0xFFFFFFFF80100000`.

Low physical memory used by stage2:

| Range | Use |
|---|---|
| `0x0500`–`0x06FF` | boot header read buffer |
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
