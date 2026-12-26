; SPDX-License-Identifier: GPL-2.0-only
; -----------------------------------------------------------------------------
; QimingOS stage 2 bootloader
;
; Loaded by stage 1 at 0x0000:0xA000 and runs in 16-bit real mode. It:
;   1. enables the A20 line
;   2. collects the E820 memory map into low memory at 0x8100
;   3. loads the flat kernel image (header at LBA 64, body at LBA 65) into a
;      low-memory bounce buffer at 0x10000 (max 512 KiB)
;   4. writes struct boot_info at 0x8000
;   5. builds 4-level page tables with three views of physical memory:
;        identity   0x0000000000000000 -> phys 0   (dropped later by the kernel)
;        kernel     0xFFFFFFFF80000000 -> phys 0   (kernel linked at ...80100000)
;        physmap    0xFFFFFFFFC0000000 -> phys 0
;   6. enters long mode, copies the kernel to physical 1 MiB and jumps to the
;      higher-half entry point 0xFFFFFFFF80100000.
;
; Low-memory map used here:
;   0x0000 - 0x04FF  BIOS data / IVT
;   0x0500 - 0x06FF  kernel header read buffer
;   0x0700 - 0x07FF  cd memory-boot marker ("QBDC" set by stage 1) + probe scratch
;   0x1000 - 0x7FFF  page tables (see below)
;   0x8000 - 0x80FF  boot_info
;   0x8100 - 0x86FF  E820 entries (64 * 24 bytes)
;   0x8F00 - ...     boot stack (grows down)
;   0xA000 - 0xFFFF  this bootloader
;   0x10000 - 0x8FFFF kernel bounce buffer (512 KiB)
;
; Page table layout:
;   0x1000 PML4
;   0x2000 PDPT identity   (PML4[0])
;   0x3000 PD   identity   0 .. 1 GiB, 2 MiB pages
;   0x4000 PDPT higher     (PML4[511])  [510] -> 0x7000, [511] -> 0x5000
;   0x5000 PD   physmap    0 .. 1 GiB  (virtual 0xFFFFFFFFC0000000)
;   0x7000 PD   kernel     0 .. 1 GiB  (virtual 0xFFFFFFFF80000000)
; -----------------------------------------------------------------------------
BITS 16
ORG 0xA000

; Checked by stage 1 before relocating the BIOS-loaded CD image.
stage2_magic:
    dd 0x32534451          ; "QDS2"

%define BOOTINFO        0x8000
%define E820_BUF        0x8100
%define E820_MAX        64
%define HEADER_BUF      0x0500
%define DAP_ADDR        dap
%define KERNEL_LBA      64
%define KERNEL_LOW      0x10000
%define KERNEL_MAX_SECS 1024
%define STACK_TOP       0x8F00
%define BOOTINFO_MAGIC  0x31494251      ; bytes "QIB1"

; Uncomment to print boot diagnostics on COM1 (115200 8N1): "S2" + boot drive
; on entry, and "!" + INT 13h AH/DL when a disk read fails. Off by default so
; the kernel console starts with a clean serial log.
; %define DEBUG_SERIAL

start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, STACK_TOP
    cld
    mov [boot_drive], dl

%ifdef DEBUG_SERIAL
    call serial_init
    mov al, 'S'
    call serial_putc
    mov al, '2'
    call serial_putc
    mov al, 10
    call serial_putc
    mov al, dl
    call serial_hex
    mov al, 10
    call serial_putc
%endif

    call enable_a20
    call do_e820
    cmp dword [0x0700], 0x43444251      ; "QBDC": CD memory boot marker
    je .memory_boot
    call load_kernel
    jmp .loaded
.memory_boot:
    mov dword [kernel_src], 0xFE00
    call load_kernel_mem
.loaded:
    call fill_bootinfo
    jmp enter_long_mode

; ---------------------------------------------------------------- A20 ------
enable_a20:
    in al, 0x92
    or al, 0x02
    and al, 0xFE
    out 0x92, al
    ret

; ---------------------------------------------------------------- E820 -----
do_e820:
    xor ebx, ebx
    xor bp, bp
    mov di, E820_BUF
.entry:
    mov dword [di + 20], 1          ; ACPI 3.0 extended-attributes default
    mov eax, 0xE820
    mov edx, 0x534D4150             ; "SMAP"
    mov ecx, 24
    int 0x15
    jc .done
    cmp eax, 0x534D4150
    jne .done
    inc bp
    add di, 24
    cmp bp, E820_MAX
    jae .done
    test ebx, ebx
    jnz .entry
.done:
    mov [e820_count], bp
    ret

; ------------------------------------------------------------ serial dbg ---
serial_init:
    push ax
    push dx
    mov dx, 0x3FB
    mov al, 0x80
    out dx, al
    mov dx, 0x3F8
    mov al, 1
    out dx, al
    mov dx, 0x3F9
    xor al, al
    out dx, al
    mov dx, 0x3FB
    mov al, 3
    out dx, al
    pop dx
    pop ax
    ret

; AL = character. Preserves AX, DX.
serial_putc:
    push dx
    push ax
    mov dx, 0x3FD
.wait:
    in al, dx
    test al, 0x20
    jz .wait
    pop ax
    mov dx, 0x3F8
    out dx, al
    pop dx
    ret

; AL = nibble 0..15
serial_nib:
    push ax
    cmp al, 10
    jb .digit
    add al, 'a' - 10
    jmp .emit
.digit:
    add al, '0'
.emit:
    call serial_putc
    pop ax
    ret

; AL = byte, prints two hex digits. Preserves AX.
serial_hex:
    push ax
    push ax
    shr al, 4
    call serial_nib
    pop ax
    and al, 0x0F
    call serial_nib
    pop ax
    ret

; ---------------------------------------------------------------- disk -----
; Read sectors described by the DAP at DAP_ADDR. Retries a few times.
disk_read:
    mov bp, 3
.retry:
    mov si, DAP_ADDR
    mov ah, 0x42
    mov dl, [boot_drive]
    int 0x13
    jnc .ok
    mov [last_err], ah
    mov [last_dl], dl
    xor ah, ah                      ; reset disk system and retry
    mov dl, [boot_drive]
    int 0x13
    dec bp
    jnz .retry
%ifdef DEBUG_SERIAL
    mov al, '!'
    call serial_putc
    mov al, [last_err]
    call serial_hex
    mov al, [last_dl]
    call serial_hex
    mov al, 10
    call serial_putc
%endif
    mov si, msg_disk
    jmp fatal
.ok:
    ret

; Load the kernel header, validate it, then read the kernel into KERNEL_LOW.
load_kernel:
    ; --- boot header (one sector at LBA 64) ---
    ; Disk address packet layout: size(1) reserved(1) count(2) offset(2)
    ; segment(2) lba(8), so the field offsets below are +2/+4/+6/+8/+12.
    mov word [DAP_ADDR + 2], 1          ; count
    mov word [DAP_ADDR + 4], HEADER_BUF ; offset
    mov word [DAP_ADDR + 6], 0          ; segment
    mov dword [DAP_ADDR + 8], KERNEL_LBA
    mov dword [DAP_ADDR + 12], 0
    call disk_read

    cmp dword [HEADER_BUF], 0x424B4D51  ; "QMKB"
    jne .bad_header
    cmp dword [HEADER_BUF + 4], 1       ; version
    jne .bad_header
    mov eax, [HEADER_BUF + 8]           ; kernel size in 512-byte sectors
    test eax, eax
    jz .bad_header
    cmp eax, KERNEL_MAX_SECS
    ja .bad_header
    mov [kernel_sectors], ax

    ; --- kernel body: 64-sector (32 KiB) chunks ---
    mov word [load_done], 0
    mov word [load_chunk], 0
.loop:
    mov ax, [kernel_sectors]
    sub ax, [load_done]
    jz .done
    cmp ax, 64
    jbe .chunk_ok
    mov ax, 64
.chunk_ok:
    mov [DAP_ADDR + 2], ax              ; count
    mov word [DAP_ADDR + 4], 0          ; offset
    mov bx, [load_chunk]
    shl bx, 11                          ; 32 KiB = 0x800 paragraphs
    add bx, 0x1000                      ; start at linear 0x10000
    mov [DAP_ADDR + 6], bx              ; segment
    movzx ebx, word [load_done]
    add ebx, KERNEL_LBA + 1             ; body starts at LBA 65
    mov [DAP_ADDR + 8], ebx             ; lba low
    mov dword [DAP_ADDR + 12], 0        ; lba high
    call disk_read
    mov ax, [DAP_ADDR + 2]
    add [load_done], ax
    inc word [load_chunk]
    jmp .loop
.done:
    ret
.bad_header:
    mov si, msg_header
    jmp fatal

; CD memory boot: the BIOS loaded the whole boot image at 0x7C00, so the
; kernel header is at 0x7C00 + 64*512 = 0xFC00 and the kernel body at 0xFE00.
; Nothing needs to be read through INT 13h; the body is copied to 1 MiB in
; long mode (source 0xFE00 and destination 0x100000 do not overlap).
load_kernel_mem:
    cmp dword [0xFC00], 0x424B4D51      ; "QMKB"
    jne .bad_header
    cmp dword [0xFC00 + 4], 1           ; version
    jne .bad_header
    mov eax, [0xFC00 + 8]               ; kernel size in 512-byte sectors
    test eax, eax
    jz .bad_header
    cmp eax, KERNEL_MAX_SECS
    ja .bad_header
    mov [kernel_sectors], ax
    ret
.bad_header:
    mov si, msg_header
    jmp fatal

; ------------------------------------------------------------ boot_info ----
fill_bootinfo:
    mov dword [BOOTINFO + 0], BOOTINFO_MAGIC
    mov dword [BOOTINFO + 4], 1
    mov dword [BOOTINFO + 8], 0x100000      ; kernel_phys low
    mov dword [BOOTINFO + 12], 0            ; kernel_phys high
    movzx eax, word [kernel_sectors]
    shl eax, 9
    mov [BOOTINFO + 16], eax                ; kernel_size low
    mov dword [BOOTINFO + 20], 0            ; kernel_size high
    mov dword [BOOTINFO + 24], 0x80100000   ; kernel_entry low  (0xFFFFFFFF80100000)
    mov dword [BOOTINFO + 28], 0xFFFFFFFF   ; kernel_entry high
    mov dword [BOOTINFO + 32], E820_BUF     ; e820_addr low
    mov dword [BOOTINFO + 36], 0            ; e820_addr high
    movzx eax, word [e820_count]
    mov [BOOTINFO + 40], eax                ; e820_count
    movzx eax, byte [boot_drive]
    mov [BOOTINFO + 44], eax                ; boot_drive
    ret

; ------------------------------------------------------- page tables ------
build_page_tables:
    ; zero 0x1000 .. 0x6FFF (PML4, PDPTs and PD_phys/PD_id; PD_kern at 0x7000
    ; is filled explicitly but clear it too for hygiene)
    mov edi, 0x1000
    xor eax, eax
    mov ecx, 7 * 1024 / 4
    cld
    rep stosd

    ; PML4[0]   -> PDPT_id (0x2000), present|write
    mov dword [0x1000 + 0 * 8], 0x2003
    ; PML4[511] -> PDPT_kern (0x4000), present|write
    mov dword [0x1000 + 511 * 8], 0x4003

    ; PDPT_id[0] -> PD_id (0x3000)
    mov dword [0x2000 + 0 * 8], 0x3003

    ; PDPT_kern[510] -> PD_kern (0x7000): 0xFFFFFFFF80000000 .. 0xFFFFFFFFBFFFFFFF
    mov dword [0x4000 + 510 * 8], 0x7003
    ; PDPT_kern[511] -> PD_phys (0x5000): 0xFFFFFFFFC0000000 .. 0xFFFFFFFFFFFFFFFF
    mov dword [0x4000 + 511 * 8], 0x5003

    ; PD_id at 0x3000, PD_phys at 0x5000, PD_kern at 0x7000
    mov di, 0x3000
    call fill_pd
    mov di, 0x5000
    call fill_pd
    mov di, 0x7000
    call fill_pd
    ret

; Fill the page directory at DI with 512 present|writable|2MiB entries
; covering physical 0 .. 1 GiB.
fill_pd:
    mov eax, 0x83                   ; P | RW | PS(2MiB)
    mov ecx, 512
.fill:
    mov [di], eax
    mov dword [di + 4], 0
    add eax, 0x200000
    add di, 8
    dec ecx
    jnz .fill
    ret

; ------------------------------------------------------- long mode --------
enter_long_mode:
    call build_page_tables

    cli
    lgdt [gdt_desc]

    ; PAE (CR4.PAE = bit 5)
    mov eax, cr4
    or eax, 0x20
    mov cr4, eax

    ; CR3 = PML4 at 0x1000
    mov eax, 0x1000
    mov cr3, eax

    ; EFER.LME (bit 8)
    mov ecx, 0xC0000080
    rdmsr
    or eax, 0x100
    wrmsr

    ; protect mode first
    mov eax, cr0
    or eax, 0x1
    mov cr0, eax
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax

    ; paging on
    mov eax, cr0
    or eax, 0x80000000
    mov cr0, eax

    ; far jump into a 64-bit code segment
    jmp dword 0x08:long_mode_entry

; ------------------------------------------------------- fatal ------------
fatal:
    mov ah, 0x0E
    mov bx, 0x0007
.print:
    lodsb
    test al, al
    jz .hang
    int 0x10
    jmp .print
.hang:
    cli
    hlt
    jmp .hang

; ------------------------------------------------------- 64-bit part -------
BITS 64
long_mode_entry:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov rsp, STACK_TOP
    cld

    ; copy kernel body from the low bounce buffer (or 0xFE00 on CD boot) to
    ; physical 1 MiB
    mov rsi, [kernel_src]
    mov rdi, 0x100000
    movzx ecx, word [kernel_sectors]
    shl ecx, 7                      ; sectors * 512 / 4 dwords
    rep movsd

    ; jump to the higher-half entry point
    mov rax, 0xFFFFFFFF80100000
    jmp rax

; ------------------------------------------------------- data --------------
BITS 16
align 8
gdt:
    dq 0
    dq 0x00AF9A000000FFFF          ; 0x08: 64-bit code, DPL0
    dq 0x00CF92000000FFFF          ; 0x10: flat data, DPL0
gdt_end:
gdt_desc:
    dw gdt_end - gdt - 1
    dd gdt

align 16
dap:
    db 0x10                         ; DAP size
    db 0
    dw 0                            ; sector count
    dw 0                            ; buffer offset
    dw 0                            ; buffer segment
    dq 0                            ; LBA

boot_drive:     db 0
kernel_src:     dq KERNEL_LOW
last_err:       db 0
last_dl:        db 0
kernel_sectors: dw 0
load_done:      dw 0
load_chunk:     dw 0
e820_count:     dw 0

msg_disk:   db "QimingOS: disk read error", 13, 10, 0
msg_header: db "QimingOS: invalid kernel header (QMKB)", 13, 10, 0
