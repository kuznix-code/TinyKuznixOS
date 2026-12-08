# TinyKuznixOS build.  `make` builds the amd64 UEFI ISO.  Needs: clang, lld, gcc, python3, mtools, dosfstools, xorriso.
ARCH    ?= amd64
OUT     := build/$(ARCH)
ROOTFS  ?=                       # optional extra rootfs dir (e.g. extracted Alpine minirootfs), see scripts/fetch-rootfs.sh

ifneq ($(ARCH),amd64)
$(error ARCH=$(ARCH): only amd64 is implemented so far - see docs/PORTING.md and arch/$(ARCH)/README.md)
endif

KSRC := src/core/klib.c src/core/mm.c src/core/main.c src/core/syscalls.c src/fs/tar.c src/fs/elf.c \
        src/drivers/input.c src/gui/gui.c src/arch/x86_64/cpu.c src/arch/x86_64/efi.c
KOBJ := $(patsubst %.c,$(OUT)/%.o,$(KSRC))
KCFLAGS := -target x86_64-unknown-windows -ffreestanding -fno-builtin -fno-stack-protector -mno-red-zone \
           -mgeneral-regs-only -fshort-wchar -O2 -Wall -Wno-unused-function -fno-asynchronous-unwind-tables -fno-pic

UCFLAGS := -static -nostdlib -ffreestanding -fno-pic -no-pie -fno-stack-protector -O2 -Wall -fno-asynchronous-unwind-tables
UPROGS  := tksh hello gfxdemo

all: iso
iso: $(OUT)/tinykuznixos-$(ARCH).iso

$(OUT)/%.o: %.c src/tk.h
	@mkdir -p $(dir $@)
	clang $(KCFLAGS) -c $< -o $@

$(OUT)/BOOTX64.EFI: $(KOBJ)
	lld-link /subsystem:efi_application /entry:efi_main /nodefaultlib /fixed:no /base:0x140000000 /out:$@ $^

$(OUT)/root/bin/%: userland/%.c userland/ulib.h
	@mkdir -p $(dir $@)
	gcc $(UCFLAGS) -o $@ $<

$(OUT)/initrd.tar: $(addprefix $(OUT)/root/bin/,$(UPROGS)) $(wildcard rootfs-overlay/*/*)
	rm -rf $(OUT)/stage && mkdir -p $(OUT)/stage
	[ -z "$(ROOTFS)" ] || cp -a $(ROOTFS)/. $(OUT)/stage/
	mkdir -p $(OUT)/stage/bin $(OUT)/stage/etc $(OUT)/stage/dev $(OUT)/stage/tmp
	cp -a rootfs-overlay/. $(OUT)/stage/
	cp $(addprefix $(OUT)/root/bin/,$(UPROGS)) $(OUT)/stage/bin/
	python3 tools/mkinitrd.py $(OUT)/stage $@

$(OUT)/tinykuznixos-$(ARCH).iso: $(OUT)/BOOTX64.EFI $(OUT)/initrd.tar
	scripts/build-iso.sh $(OUT)/BOOTX64.EFI $(OUT)/initrd.tar $@

run: iso
	scripts/run-qemu.sh $(OUT)/tinykuznixos-$(ARCH).iso

clean:
	rm -rf build
.PHONY: all iso run clean
