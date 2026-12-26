; SPDX-License-Identifier: GPL-2.0-only
; -----------------------------------------------------------------------------
; QimingOS stage 1 boot sector (512 bytes, loaded by the BIOS at 0x7C00)
;
; Job: load stage 2 and jump to it. Two boot media are supported:
;
;   * raw disk (tools/mkimage.py): INT 13h LBA reads copy LBA 1..40 (stage 2)
;     to 0x0A00:0x0000 = linear 0xA000, then jump to 0xA004.
;   * El Torito no-emulation CD (tools/mkiso.py): SeaBIOS loads the whole
;     boot image (which is the same qiming.img layout) at 0x7C00 and does
;     not register an INT 13h CD drive, so stage 2 is already in memory at
;     0x7E00. Stage 1 checks a 1-sector probe read first; when INT 13h is
;     unavailable it copies stage 2 from 0x7E00 to 0xA000 (backwards, the
;     ranges overlap) and sets the "QBDC" memory-boot marker at 0x0700 that
;     stage 2 looks at.
;
; Disk layout produced by tools/mkimage.py:
;     LBA 0          stage 1 (this file)
;     LBA 1 .. 40    stage 2, loaded at 0x0A00:0x0000 = linear 0xA000 (20 KiB max)
;     LBA 64         kernel boot header (QMKB)
;     LBA 65 ..      flat kernel image
; -----------------------------------------------------------------------------
BITS 16
ORG 0x7C00

%define STAGE2_LBA    1
%define STAGE2_SECTS  40
; Stage 2 is linked at 0x0000:0xA000 (linear 0xA000), so its segment is
; 0xA000 / 16 = 0x0A00. (0xA000:0 would be linear 0xA0000, i.e. VGA memory.)
%define STAGE2_SEG    0x0A00
; Stage 2 starts with a 4-byte "QDS2" magic so the CD path can validate the
; BIOS-loaded image before relocating it; the entry point follows the magic.
%define STAGE2_MAGIC  0x32534451        ; "QDS2"
%define STAGE2_ENTRY  0x0004
%define MEM_MARKER    0x43444251        ; "QBDC"
%define MARKER_ADDR   0x0700

start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00

    mov [boot_drive], dl

    ; One-sector INT 13h probe of LBA 1 (which starts with the stage 2 magic)
    ; into scratch memory. On a real disk the read fills 0x0700 with "QDS2";
    ; SeaBIOS on a no-emulation CD has no usable INT 13h drive here, so the
    ; probe fails or returns without reading anything.
    mov si, dap_probe
    mov ah, 0x42
    mov dl, [boot_drive]
    int 0x13
    jc .cd_boot
    cmp dword [MARKER_ADDR], STAGE2_MAGIC
    jne .cd_boot

    ; Normal raw disk boot: load all of stage 2 on top of itself at 0xA000.
    mov dword [MARKER_ADDR], 0
    mov si, dap
    mov ah, 0x42
    mov dl, [boot_drive]
    int 0x13
    jc .cd_boot
    jmp .go

.cd_boot:
    ; El Torito no-emulation: the whole boot image was loaded at 0x7C00, so
    ; stage 2 is at 0x7E00. Validate its magic before trusting it.
    cmp dword [0x7E00], STAGE2_MAGIC
    jne .fail
    mov dword [MARKER_ADDR], MEM_MARKER
    mov si, 0x7E00 + STAGE2_SECTS * 512 - 4
    mov di, 0xA000 + STAGE2_SECTS * 512 - 4
    mov cx, STAGE2_SECTS * 512 / 4
    std
    rep movsd
    cld

.go:
    mov dl, [boot_drive]
    jmp STAGE2_SEG:STAGE2_ENTRY

.fail:
    mov si, msg_fail
.print:
    lodsb
    test al, al
    jz .hang
    mov ah, 0x0E
    mov bx, 0x0007
    int 0x10
    jmp .print
.hang:
    cli
    hlt
    jmp .hang

boot_drive: db 0
msg_fail:   db "QimingOS: stage1 could not load stage2", 13, 10, 0

align 4
dap_probe:
    db 0x10
    db 0
    dw 1
    dw 0x0700
    dw 0x0000
    dq STAGE2_LBA

align 4
dap:
    db 0x10
    db 0
    dw STAGE2_SECTS
    dw 0x0000
    dw STAGE2_SEG
    dq STAGE2_LBA

times 510 - ($ - $$) db 0
dw 0xAA55
