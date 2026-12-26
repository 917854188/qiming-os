# QimingOS build system
# Requires: gcc, ld, objcopy, nasm, python3, qemu-system-x86_64

CC      := gcc
LD      := ld
NASM    := nasm
OBJCOPY := objcopy
PYTHON  := python3

BUILD   := build

# Kconfig-style configuration: .config (written by "make defconfig",
# "make oldconfig" or "make menuconfig") is compiled into build/config.mk
# and build/autoconf.h.  Without a .config file every symbol takes its
# Kconfig default (all features enabled).
CONFIG_FILE ?= .config
-include $(BUILD)/config.mk
CONFIG_USERLAND ?= y
CONFIG_DEMO_REPO ?= y
CONFIG_EMBEDDED_TESTS ?= y
CONFIG_DEV ?= y
CONFIG_QFS ?= y

CFLAGS  := -std=gnu11 -ffreestanding -fno-pie -fno-pic -mcmodel=kernel \
           -march=x86-64 -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mno-80387 \
           -mno-avx -mno-avx2 \
           -fno-stack-protector -fno-asynchronous-unwind-tables \
           -Wall -Wextra -Wno-unused-parameter -O2 -Ikernel -Iinclude/uapi \
           -include $(BUILD)/autoconf.h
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

# Optional directory tree merged into the initrd at pack time (used by
# distro recipes, e.g. distro/minimal).  Files with the same path replace
# the default ones.
INITRD_OVERLAY ?=
OVERLAY_FILES := $(if $(strip $(INITRD_OVERLAY)),$(shell find $(INITRD_OVERLAY) -type f 2>/dev/null | sort))
USERLAND_PROGS := sh echo cat ls rm mkdir kill cp touch head tail wc grep sleep qpm mv uname wget tcpserv id chmod chown su
USERLAND_BINS :=
ifeq ($(CONFIG_USERLAND),y)
ifneq ($(wildcard $(USERLAND_DIR)/Makefile),)
USERLAND_BINS := $(addprefix $(BUILD)/initrd/root/bin/,$(USERLAND_PROGS))
endif
endif

# Ring-3 self-test programs, packed in the initrd when CONFIG_EMBEDDED_TESTS=y.
TEST_PROGS := sigtest heaptest devtest sighandler jobtest socktest permtest
EMBEDDED_TEST_BINS :=
ifeq ($(CONFIG_EMBEDDED_TESTS),y)
EMBEDDED_TEST_BINS := $(addprefix $(BUILD)/initrd/root/bin/,$(TEST_PROGS))
endif

# /repo demo package repository, packed when CONFIG_DEMO_REPO=y.
REPO_BIN :=
ifeq ($(CONFIG_DEMO_REPO),y)
REPO_BIN := $(BUILD)/initrd/root/repo/pool/hello/hello-1.0.0-x86_64.qpk
endif

KERNEL_C   := $(wildcard kernel/*.c)
KERNEL_ASM := kernel/entry.asm kernel/interrupts.asm kernel/sysentry.asm kernel/userprog.asm
KERNEL_OBJS := $(patsubst kernel/%.c,$(BUILD)/obj/%.o,$(KERNEL_C)) \
               $(patsubst kernel/%.asm,$(BUILD)/obj/%.o,$(KERNEL_ASM))

.PHONY: all kernel boot image img iso release run test clean defconfig oldconfig menuconfig mrproper

all: image

kernel: $(BUILD)/kernel.bin
boot: $(BUILD)/stage1.bin $(BUILD)/stage2.bin
image: $(BUILD)/qiming.img $(BUILD)/data.img
img: image
iso: $(BUILD)/qiming.iso

# Release set (source tarballs, images, checksums, optional gpg signature).
release:
	bash tools/mkrelease.sh --out "$(BUILD)/release"

run: image
	qemu-system-x86_64 -drive format=raw,file=$(BUILD)/qiming.img -m 256M \
		-drive format=raw,file=$(BUILD)/data.img,index=1,if=ide \
		-display none -serial stdio -monitor none -no-reboot

test: image
	$(PYTHON) scripts/test.py

clean:
	rm -rf $(BUILD)

# Kconfig targets.  Editing .config makes build/config.mk out of date; the
# rule below regenerates it (and build/autoconf.h) and clears the staged
# initrd so files from a previous configuration do not survive.
defconfig:
	$(PYTHON) scripts/kconfig.py defconfig --config $(CONFIG_FILE)

oldconfig:
	$(PYTHON) scripts/kconfig.py oldconfig --config $(CONFIG_FILE)

menuconfig:
	$(PYTHON) scripts/kconfig.py menuconfig --config $(CONFIG_FILE)

mrproper: clean
	rm -f $(CONFIG_FILE)

$(BUILD)/config.mk: Kconfig scripts/kconfig.py $(wildcard $(CONFIG_FILE))
	@mkdir -p $(BUILD)
	$(PYTHON) scripts/kconfig.py syncconfig --config $(CONFIG_FILE) --out $(BUILD)/config.mk --header $(BUILD)/autoconf.h
	rm -rf $(BUILD)/initrd/root $(BUILD)/initrd.img

$(BUILD)/autoconf.h: $(BUILD)/config.mk
	@mkdir -p $(BUILD)
	$(PYTHON) scripts/kconfig.py syncconfig --config $(CONFIG_FILE) --out $(BUILD)/config.mk --header $(BUILD)/autoconf.h

$(BUILD)/obj/%.o: kernel/%.c $(BUILD)/config.mk $(BUILD)/autoconf.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/obj/%.o: kernel/%.asm
	@mkdir -p $(dir $@)
	$(NASM) $(ASMFLAGS) $< -o $@

# kernel/userprog.asm incbin's the fault demo and the initrd archive.
# Pass their actual paths through -D so a custom BUILD directory embeds its
# own files instead of the default build/ tree.
$(BUILD)/obj/userprog.o: kernel/userprog.asm $(BUILD)/user/fault.elf $(BUILD)/initrd.img
	@mkdir -p $(dir $@)
	$(NASM) $(ASMFLAGS) -DINITRD_PATH='"$(BUILD)/initrd.img"' -DFAULT_PATH='"$(BUILD)/user/fault.elf"' $< -o $@

$(BUILD)/user/%.o: user/%.c include/uapi/qiming/syscall.h
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(BUILD)/user/%.elf: $(BUILD)/user/%.o user/user.ld
	$(LD) $(USER_LDFLAGS) -o $@ $<

# Initrd contents: /sbin/init (the init ELF), /bin/hello (execve demo),
# /etc/motd, /etc/passwd (root and uid 1000 accounts for the multi-user
# slice) and /lib/modules/hello.ko (an example loadable kernel module,
# M4 slice 3.4), plus the self-test programs (/bin/sigtest, /bin/heaptest,
# /bin/devtest, /bin/sighandler, /bin/jobtest, /bin/socktest and
# /bin/permtest) when CONFIG_EMBEDDED_TESTS=y,
# /etc/hosts (name resolution entries for the DNS slice), the /repo demo
# repository when CONFIG_DEMO_REPO=y and the qiming-userland programs when
# CONFIG_USERLAND=y and a built checkout is found.  A default build packs
# 38 files (15 without userland, 6 with every Kconfig symbol off).
$(BUILD)/initrd/root/sbin/init: $(BUILD)/user/init.elf
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/initrd/root/bin/hello: $(BUILD)/user/hello.elf
	@mkdir -p $(dir $@)
	cp $< $@

ifeq ($(CONFIG_EMBEDDED_TESTS),y)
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

$(BUILD)/initrd/root/bin/socktest: $(BUILD)/user/socktest.elf
	@mkdir -p $(dir $@)
	cp $< $@

$(BUILD)/initrd/root/bin/permtest: $(BUILD)/user/permtest.elf
	@mkdir -p $(dir $@)
	cp $< $@
endif

$(BUILD)/initrd/root/etc/motd:
	@mkdir -p $(dir $@)
	printf 'QimingOS 0.1.0 -- hello from the ramfs\n' > $@

# Static host names used by `dns` and wget (M5 slice 5.2).  The addresses are
# the QEMU slirp gateway and the slirp DNS/WINS server.
$(BUILD)/initrd/root/etc/hosts:
	@mkdir -p $(dir $@)
	printf '127.0.0.1 localhost\n10.0.2.2 host\n10.0.2.3 dns\n' > $@

# Local accounts for the multi-user permissions slice (M5 slice 5.4).
$(BUILD)/initrd/root/etc/passwd:
	@mkdir -p $(dir $@)
	printf 'root:x:0:0:root:/root:/bin/sh\nuser:x:1000:1000:user:/home/user:/bin/sh\n' > $@

# Example loadable kernel module: an ELF64 relocatable object (ET_REL) built
# with the kernel's freestanding flags and loaded with `insmod` at run time.
$(BUILD)/modules/hello.ko: kernel/modules/hello.c include/qiming/module.h $(BUILD)/config.mk $(BUILD)/autoconf.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -Iinclude -c $< -o $@

$(BUILD)/initrd/root/lib/modules/hello.ko: $(BUILD)/modules/hello.ko
	@mkdir -p $(dir $@)
	cp $< $@

ifeq ($(CONFIG_DEMO_REPO),y)
# Demo package repository for qpm: /repo/index.json + /repo/pool/hello/hello-1.0.0-x86_64.qpk
# (docs/package-format.md). The payload is the /bin/hello ELF plus a text file.
$(BUILD)/repo/hello.txt:
	@mkdir -p $(dir $@)
	printf 'qiming package hello 1.0.0\\n' > $@

$(BUILD)/initrd/root/repo/pool/hello/hello-1.0.0-x86_64.qpk: tools/mkpkg.py $(BUILD)/user/hello.elf $(BUILD)/repo/hello.txt
	@mkdir -p $(dir $@)
	$(PYTHON) tools/mkpkg.py $(BUILD)/initrd/root/repo hello 1.0.0 x86_64 "Example QimingOS package" $(BUILD)/user/hello.elf:usr/bin/qhello $(BUILD)/repo/hello.txt:usr/share/qhello.txt
endif

$(BUILD)/initrd.img: tools/mkinitrd.py $(BUILD)/initrd/root/sbin/init $(BUILD)/initrd/root/bin/hello $(BUILD)/initrd/root/lib/modules/hello.ko $(EMBEDDED_TEST_BINS) $(BUILD)/initrd/root/etc/motd $(BUILD)/initrd/root/etc/hosts $(BUILD)/initrd/root/etc/passwd $(REPO_BIN) $(USERLAND_BINS) $(OVERLAY_FILES)
	$(PYTHON) tools/mkinitrd.py $@ $(BUILD)/initrd/root $(if $(strip $(INITRD_OVERLAY)),"$(INITRD_OVERLAY)")

ifeq ($(CONFIG_USERLAND),y)
ifneq ($(wildcard $(USERLAND_DIR)/Makefile),)
.PHONY: userland-build
userland-build:
	$(MAKE) -C $(USERLAND_DIR)

$(BUILD)/initrd/root/bin/%: userland-build
	@mkdir -p $(dir $@)
	cp $(USERLAND_DIR)/build/$*.elf $@
endif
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

# Bootable El Torito CD image: wraps the raw disk image as a no-emulation
# boot image (tools/mkiso.py). Boot it with "qemu-system-x86_64 -cdrom ...".
$(BUILD)/qiming.iso: $(BUILD)/qiming.img tools/mkiso.py
	@mkdir -p $(BUILD)
	$(PYTHON) tools/mkiso.py $@ $(BUILD)/qiming.img

# QFS1 data disk: attached as the second IDE disk (ata1) and mounted at /disk.
$(BUILD)/data.img: tools/mkfs.py
	@mkdir -p $(BUILD)
	$(PYTHON) tools/mkfs.py $@
