# TinyKuznixOS build.  `make` builds the amd64 UEFI ISO.  Needs: clang, lld, gcc, python3, mtools, dosfstools, xorriso.
ARCH    ?= amd64
OUT     := build/$(ARCH)
ROOTFS  ?=                       # optional extra rootfs dir (e.g. extracted Alpine minirootfs), see scripts/fetch-rootfs.sh
OVERLAY ?= rootfs-overlay

ifneq ($(ARCH),amd64)
$(error ARCH=$(ARCH): only amd64 is implemented so far - see docs/PORTING.md and arch/$(ARCH)/README.md)
endif

KSRC := src/core/klib.c src/core/mm.c src/core/main.c src/core/sched.c src/core/syscalls.c src/core/sys_fs.c \
        src/core/sys_proc.c src/fs/tar.c src/fs/vfs.c src/fs/file.c src/fs/proc.c src/fs/elf.c \
        src/drivers/input.c src/drivers/pci.c src/drivers/tty.c src/drivers/usb.c src/drivers/e1000.c src/drivers/virtio_net.c src/net/net.c src/net/sock.c src/gui/gui.c \
        src/arch/x86_64/cpu.c src/arch/x86_64/boot.c
KOBJ := $(patsubst %.c,$(OUT)/%.o,$(KSRC))
EFIOBJ := $(OUT)/src/arch/x86_64/efi.o
BIOSOBJ := $(OUT)/src/arch/x86_64/bios.o
KCFLAGS := -target x86_64-unknown-windows -ffreestanding -fno-builtin -fno-stack-protector -mno-red-zone \
           -mgeneral-regs-only -fshort-wchar -O2 -Wall -Wno-unused-function -fno-asynchronous-unwind-tables -fno-pic

# Build variants:  MODE=server|desktop (default server = no desktop)   ROOTFS= (empty = built-in rootfs, or a dir with an unpacked Alpine minirootfs)
MODE    ?= server
ifeq ($(filter $(MODE),server desktop),)
$(error MODE must be server or desktop)
endif
UCC     ?= musl-gcc
UCFLAGS := -static -O2 -march=x86-64 -mtune=generic -Wall -Wno-format-truncation
UPROGS  := tkinit tksh tkbox tkfetch tktest hello gfxdemo

all: iso
iso: $(OUT)/tinykuznixos-$(ARCH).iso

$(OUT)/%.o: %.c src/tk.h src/core/sys.h src/net/net.h
	@mkdir -p $(dir $@)
	clang $(KCFLAGS) -c $< -o $@

$(OUT)/BOOTX64.EFI: $(KOBJ) $(EFIOBJ)
	lld-link /subsystem:efi_application /entry:efi_main /nodefaultlib /fixed:no /base:0x140000000 /out:$@ $^

# legacy BIOS kernel: the same objects linked at a fixed 1 MiB base, flattened into a multiboot2 image (GRUB loads it)
$(OUT)/tkbios.exe: $(KOBJ) $(BIOSOBJ)
	lld-link /subsystem:native /entry:bios_entry /nodefaultlib /fixed /base:0x100000 /out:$@ $^

$(OUT)/tkkernel.bin: $(OUT)/tkbios.exe tools/pe2mb2.py
	python3 tools/pe2mb2.py $< $@

$(OUT)/root/bin/%: userland/%.c
	@mkdir -p $(dir $@)
	$(UCC) $(UCFLAGS) -o $@ $<

# initrd = [Alpine rootfs] + overlay + TinyKuznixOS programs.  Alpine's /sbin/init and /bin/busybox are never overwritten.
$(OUT)/initrd.tar: $(addprefix $(OUT)/root/bin/,$(UPROGS)) $(shell find $(OVERLAY) -type f 2>/dev/null) tools/terminfo-install.sh Makefile
	rm -rf $(OUT)/stage && mkdir -p $(OUT)/stage
	[ -z "$(ROOTFS)" ] || cp -a $(ROOTFS)/. $(OUT)/stage/
	mkdir -p $(OUT)/stage/bin $(OUT)/stage/sbin $(OUT)/stage/usr/bin $(OUT)/stage/etc $(OUT)/stage/dev $(OUT)/stage/proc $(OUT)/stage/sys $(OUT)/stage/tmp $(OUT)/stage/run
	cp -a $(OVERLAY)/. $(OUT)/stage/
	tools/terminfo-install.sh $(OUT)/stage/usr/share/terminfo
	cp $(OUT)/root/bin/tkinit $(OUT)/stage/sbin/tkinit
	cp $(OUT)/root/bin/tksh $(OUT)/stage/bin/tksh
	cp $(OUT)/root/bin/tkfetch $(OUT)/root/bin/tktest $(OUT)/root/bin/hello $(OUT)/root/bin/gfxdemo $(OUT)/stage/usr/bin/
	printf 'mode=$(MODE)\ninit=/sbin/tkinit\n' > $(OUT)/stage/etc/tk.conf
	if [ -z "$(ROOTFS)" ]; then \
	  cp $(OUT)/root/bin/tkbox $(OUT)/stage/bin/tkbox; \
	  for a in `$(OUT)/root/bin/tkbox --list`; do ln -sf tkbox $(OUT)/stage/bin/$$a; done; \
	  ln -sf tksh $(OUT)/stage/bin/sh; ln -sf ../bin/tkbox $(OUT)/stage/sbin/reboot; ln -sf ../bin/tkbox $(OUT)/stage/sbin/poweroff; \
	  printf 'hostname=tinykuznix\nbanner=1\nshell=/bin/tksh\n' > $(OUT)/stage/etc/tkinit.conf; \
	else \
	  printf 'hostname=tinykuznix\nbanner=1\nshell=/bin/sh\n' > $(OUT)/stage/etc/tkinit.conf; \
	  echo 'PRETTY_NAME="TinyKuznixOS 0.1.1 (Alpine userland)"' >> $(OUT)/stage/etc/os-release; \
	fi
	python3 tools/mkinitrd.py $(OUT)/stage $@

$(OUT)/tinykuznixos-$(ARCH).iso: $(OUT)/BOOTX64.EFI $(OUT)/tkkernel.bin $(OUT)/initrd.tar scripts/build-iso.sh
	scripts/build-iso.sh $(OUT)/BOOTX64.EFI $(OUT)/initrd.tar $@ $(OUT)/tkkernel.bin

run: iso
	scripts/run-qemu.sh $(OUT)/tinykuznixos-$(ARCH).iso

clean:
	rm -rf build
.PHONY: all iso run clean
