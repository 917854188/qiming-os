# QimingOS build system
# Requires: gcc, ld, objcopy, nasm, python3, qemu-system-x86_64

CC      := gcc
LD      := ld
NASM    := nasm
OBJCOPY := objcopy
PYTHON  := python3

BUILD   := build

CFLAGS  := -std=gnu11 -ffreestanding -fno-pie -fno-pic -mcmodel=kernel \
           -march=x86-64 -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mno-80387 \
           -mno-avx -mno-avx2 \
           -fno-stack-protector -fno-asynchronous-unwind-tables \
           -Wall -Wextra -Wno-unused-parameter -O2 -Ikernel -Iinclude/uapi
LDFLAGS := -nostdlib -z max-page-size=0x1000 -T kernel/linker.ld
ASMFLAGS := -f elf64

# User programs (ring 3): freestanding, non-PIE, static ELF64.
USER_CFLAGS := -std=gnu11 -ffreestanding -fno-pie -fno-pic -fno-builtin \
               -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mno-80387 \
               -march=x86-64 -mno-avx -mno-avx2 \
               -fno-stack-protector -fno-asynchronous-unwind-tables \
               -Wall -Wextra -O2 -Iinclude/uapi
USER_LDFLAGS := -nostdlib -static -z max-page-size=0x1000 --build-id=none -T user/user.ld

# Optional userland programs from the separate qiming-userland repository.
# Point USERLAND_DIR at a built checkout of that repository to ship
# /bin/{sh,echo,cat,ls} in the initrd; without it the initrd only contains
# the small programs built from this tree.
USERLAND_DIR ?= ../qiming-userland
USERLAND_PROGS := sh echo cat ls rm mkdir kill cp touch head tail wc grep sleep qpm mv uname
ifneq ($(wildcard $(USERLAND_DIR)/Makefile),)
USERLAND_BINS := $(addprefix $(BUILD)/initrd/root/bin/,$(USERLAND_PROGS))
else
USERLAND_BINS :=
endif

KERNEL_C   := $(wildcard kernel/*.c)
KERNEL_ASM := kernel/entry.asm kernel/interrupts.asm kernel/sysentry.asm kernel/userprog.asm
KERNEL_OBJS := $(patsubst kernel/%.c,$(BUILD)/obj/%.o,$(KERNEL_C)) \
               $(patsubst kernel/%.asm,$(BUILD)/obj/%.o,$(KERNEL_ASM))

.PHONY: all kernel boot image run test clean

all: image

kernel: $(BUILD)/kernel.bin
boot: $(BUILD)/stage1.bin $(BUILD)/stage2.bin
image: $(BUILD)/qiming.img $(BUILD)/data.img

run: image
	qemu-system-x86_64 -drive format=raw,file=$(BUILD)/qiming.img -m 256M \
		-drive format=raw,file=$(BUILD)/data.img,index=1,if=ide \
		-display none -serial stdio -monitor none -no-reboot

test: image
	$(PYTHON) scripts/test.py

clean:
	rm -rf $(BUILD)

$(BUILD)/obj/%.o: kernel/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/obj/%.o: kernel/%.asm
	@mkdir -p $(dir $@)
	$(NASM) $(ASMFLAGS) $< -o $@

# kernel/userprog.asm incbin's the fault demo and the initrd archive.
$(BUILD)/obj/userprog.o: $(BUILD)/user/fault.elf $(BUILD)/initrd.img

$(BUILD)/user/%.o: user/%.c include/uapi/qiming/syscall.h
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD)/user/%.elf: $(BUILD)/user/%.o user/user.ld
	$(LD) $(USER_LDFLAGS) -o $@ $<

# Initrd contents: /sbin/init (the init ELF), /bin/hello (execve demo),
# /bin/sigtest (signal/small-syscall check), /bin/heaptest (brk/mmap check),
# /bin/devtest (/dev nodes and ioctl check), /bin/sighandler
# (sigaction/sigreturn and Ctrl-C check) and /etc/motd.
$(BUILD)/initrd/root/sbin/init: $(BUILD)/user/init.elf
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/initrd/root/bin/hello: $(BUILD)/user/hello.elf
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/initrd/root/bin/sigtest: $(BUILD)/user/sigtest.elf
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/initrd/root/bin/heaptest: $(BUILD)/user/heaptest.elf
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/initrd/root/bin/devtest: $(BUILD)/user/devtest.elf
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/initrd/root/bin/sighandler: $(BUILD)/user/sighandler.elf
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/initrd/root/bin/jobtest: $(BUILD)/user/jobtest.elf
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/initrd/root/etc/motd:
	@mkdir -p $(dir $@)
	printf 'QimingOS 0.1.0 -- hello from the ramfs\n' > $@

# Demo package repository for qpm: /repo/index.json + /repo/pool/hello/hello-1.0.0-x86_64.qpk
# (docs/package-format.md). The payload is the /bin/hello ELF plus a text file.
$(BUILD)/repo/hello.txt:
	@mkdir -p $(dir $@)
	printf 'qiming package hello 1.0.0\\n' > $@

$(BUILD)/initrd/root/repo/pool/hello/hello-1.0.0-x86_64.qpk: tools/mkpkg.py $(BUILD)/user/hello.elf $(BUILD)/repo/hello.txt
	@mkdir -p $(dir $@)
	$(PYTHON) tools/mkpkg.py $(BUILD)/initrd/root/repo hello 1.0.0 x86_64 "Example QimingOS package" $(BUILD)/user/hello.elf:usr/bin/qhello $(BUILD)/repo/hello.txt:usr/share/qhello.txt

$(BUILD)/initrd.img: tools/mkinitrd.py $(BUILD)/initrd/root/sbin/init $(BUILD)/initrd/root/bin/hello $(BUILD)/initrd/root/bin/sigtest $(BUILD)/initrd/root/bin/heaptest $(BUILD)/initrd/root/bin/devtest $(BUILD)/initrd/root/bin/sighandler $(BUILD)/initrd/root/bin/jobtest $(BUILD)/initrd/root/etc/motd $(BUILD)/initrd/root/repo/pool/hello/hello-1.0.0-x86_64.qpk $(USERLAND_BINS)
	$(PYTHON) tools/mkinitrd.py $@ $(BUILD)/initrd/root

ifneq ($(wildcard $(USERLAND_DIR)/Makefile),)
.PHONY: userland-build
userland-build:
	$(MAKE) -C $(USERLAND_DIR)

$(BUILD)/initrd/root/bin/%: userland-build
	@mkdir -p $(dir $@)
	cp $(USERLAND_DIR)/build/$*.elf $@
endif

$(BUILD)/kernel.elf: $(KERNEL_OBJS) kernel/linker.ld
	$(LD) $(LDFLAGS) -o $@ $(KERNEL_OBJS)

$(BUILD)/kernel.bin: $(BUILD)/kernel.elf
	$(OBJCOPY) -O binary $< $@

$(BUILD)/stage1.bin: boot/stage1.asm
	@mkdir -p $(BUILD)
	$(NASM) -f bin $< -o $@

$(BUILD)/stage2.bin: boot/stage2.asm
	@mkdir -p $(BUILD)
	$(NASM) -f bin $< -o $@

$(BUILD)/qiming.img: $(BUILD)/stage1.bin $(BUILD)/stage2.bin $(BUILD)/kernel.bin tools/mkimage.py
	$(PYTHON) tools/mkimage.py $@ $(BUILD)/stage1.bin $(BUILD)/stage2.bin $(BUILD)/kernel.bin

# QFS1 data disk: attached as the second IDE disk (ata1) and mounted at /disk.
$(BUILD)/data.img: tools/mkfs.py
	@mkdir -p $(BUILD)
	$(PYTHON) tools/mkfs.py $@
