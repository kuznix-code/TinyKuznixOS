# TinyKuznixOS build.
#   make build-deps   build the static userland (musl, busybox 1.38.0, apk-tools, nano, fastfetch) into build/deps/
#   make / make all   build-deps first, then the ISO          (NO_DEPS=1: skip build-deps, use the tiny built-in tkbox instead)
#   make iso | update | run | menuconfig | defconfig | clean
# Needs: clang, lld, gcc, make, python3 (+PIL), mtools, dosfstools, xorriso, grub-pc-bin; for build-deps also curl, meson, ninja, cmake, perl.
ARCH    ?= amd64
OUT     := build/$(ARCH)
OVERLAY ?= rootfs-overlay
DEPSDIR ?= build/deps/$(ARCH)
# DEPSROOT: static busybox / apk / nano / fastfetch installed by scripts/build-deps.sh
DEPSROOT := $(DEPSDIR)/rootfs

ifeq ($(ARCH),arm64)
include arch/arm64/arm64.mk
else ifeq ($(ARCH),i686)
include arch/i686/i686.mk
else
ifneq ($(ARCH),amd64)
$(error ARCH=$(ARCH): only amd64 is implemented so far - see docs/PORTING.md and arch/$(ARCH)/README.md)
endif

KSRC := src/core/klib.c src/core/mm.c src/core/main.c src/core/sched.c src/core/syscalls.c src/core/sys_fs.c \
        src/core/sys_proc.c src/core/abi.c src/core/abi_win.c src/core/abi_load.c src/core/firmware.c src/fs/tar.c src/fs/vfs.c src/fs/file.c src/fs/proc.c src/fs/elf.c \
        src/drivers/input.c src/drivers/pci.c src/drivers/tty.c src/drivers/usb.c src/drivers/i2c_hid.c src/drivers/e1000.c src/drivers/rtl8169.c src/drivers/hda.c src/drivers/evdev.c src/drivers/virtio_net.c src/drivers/blk.c src/net/net.c src/net/sock.c src/net/unix.c src/gui/gui.c \
        src/arch/x86_64/cpu.c src/arch/x86_64/boot.c
KOBJ := $(patsubst %.c,$(OUT)/%.o,$(KSRC))
EFIOBJ := $(OUT)/src/arch/x86_64/efi.o
BIOSOBJ := $(OUT)/src/arch/x86_64/bios.o
# optional firmware blobs copied into the initrd (/lib/firmware): make FW="rtlwifi/rtl8821cufw.bin ..." [FWDIR=/path/to/linux-firmware]
FWDIR ?= /lib/firmware
FW    ?= $(patsubst "%",%,$(CONFIG_FIRMWARE_FILES))
# build configuration: `make menuconfig` (or `make defconfig`) writes .config; every CONFIG_* not set to "n" is enabled
-include .config
cfg = $(if $(filter n,$(CONFIG_$(1))),0,1)
CFGFLAGS := $(foreach o,FIRMWARE DRV_I2C_HID DRV_E1000 DRV_RTL8169 DRV_VIRTIO_NET DRV_USB DRV_USB_NET DRV_BLK DESK_BFDI_THEME DESK_WIN11_THEME DESK_APPMENU ABI_BSD ABI_DARWIN ABI_WINDOWS ABI_ZIRCON SOUND SOUND_STARTUP SOUND_SHUTDOWN LINUX_GUI,-DCONFIG_$(o)=$(call cfg,$(o)))
# server builds contain no desktop code at all (TK_DESKTOP=0); only MODE=desktop compiles the window/bar/mouse cursor
# PROFILE=tv|phone|pda|tablet|oldphone: desktop ISO that boots into the device launcher (tklauncher)
PROFILE ?=
MODE    ?= $(if $(PROFILE),desktop,$(if $(filter y,$(CONFIG_MODE_DESKTOP)),desktop,server))
PACKS   ?= $(patsubst "%",%,$(CONFIG_PACKS))
ifeq ($(filter $(MODE),server desktop),)
$(error MODE must be server or desktop)
endif
TKDESK  := $(if $(filter desktop,$(MODE)),1,0)
KCFLAGS := -DTK_DESKTOP=$(TKDESK) $(CFGFLAGS) -target x86_64-unknown-windows -ffreestanding -fno-builtin -fno-stack-protector -mno-red-zone \
           -mgeneral-regs-only -fshort-wchar -O2 -Wall -Wno-unused-function -fno-asynchronous-unwind-tables -fno-pic

# Build variants:  MODE=server|desktop (default server = no desktop).  Both carry busybox + apk when `make build-deps` has run.
UCC     ?= $(or $(wildcard $(DEPSDIR)/musl/bin/musl-gcc),musl-gcc)
UCFLAGS := -static -Os -s -ffunction-sections -fdata-sections -Wl,--gc-sections -march=x86-64 -mtune=generic $(CFGFLAGS) -Wall -Wno-format-truncation
UPROGS  := tkwifi tkinit tksh tkbox tkfetch tktest tkinstall hello tkabi $(if $(filter desktop,$(MODE)),gfxdemo tksettings tkinstgui tklauncher $(if $(filter n,$(CONFIG_DESK_WALLPAPER)),,tkwall) $(if $(filter n,$(CONFIG_DESK_APPMENU)),,tkapps)) $(if $(filter n,$(CONFIG_SOUND)),,tkplay)

VERSION  := $(shell sed -n 's/.*TK_VERSION "\(.*\)"/\1/p' src/tk.h)
# the "-builtin" suffix is kept so older installs still find their <variant>.latest update manifest
VARIANT  := $(MODE)-builtin
# PACKS="nano fastfetch": optional Alpine packages offered by the installer (needs network at build time, see tools/mkpacks.py)
PACKS    ?=
ALPINE_VERSION ?= $(or $(patsubst "%",%,$(CONFIG_ALPINE_VERSION)),3.25)

.DEFAULT_GOAL := all
build-deps:
	scripts/build-deps.sh
menuconfig:
	python3 tools/menuconfig.py
# optional packages (menuconfig -> Packages): `make pkgs` builds just those; `make pkg-new NAME=foo` writes a custom recipe template
pkgs:
	scripts/build-deps.sh musl
pkg-new:
	@[ -n "$(NAME)" ] || { echo "usage: make pkg-new NAME=mypackage"; exit 2; }
	@[ ! -e packages/custom/$(NAME).pkg ] || { echo "packages/custom/$(NAME).pkg exists"; exit 1; }
	@printf '%s\n' 'PKG_VERSION=1.0' 'PKG_URL=https://example.org/$(NAME)-$$PKG_VERSION.tar.gz' 'PKG_KIND=app          # app: into the image, lib: static library for other packages' 'PKG_TYPE=autotools   # autotools | meson | cmake | custom (define pkg_build)' 'PKG_DEPS=""' 'PKG_OPTS=""' 'PKG_GROUP=Utilities' 'PKG_DESC="what it is"' > packages/custom/$(NAME).pkg
	@echo "wrote packages/custom/$(NAME).pkg - edit it, then enable it in 'make menuconfig' -> Packages -> Custom packages"
defconfig:
	python3 tools/menuconfig.py --default
ifeq ($(NO_DEPS),1)
all: iso
else
all:
	$(MAKE) build-deps
	$(MAKE) iso
endif
update: $(OUT)/tinykuznixos-$(VARIANT)-$(ARCH).update.tar
iso: $(OUT)/tinykuznixos-$(ARCH).iso

# changing MODE (server <-> desktop) must rebuild the kernel objects: TK_DESKTOP is compiled in
$(OUT)/mode.stamp: FORCE
	@mkdir -p $(OUT); echo "$(MODE) $(CFGFLAGS)" | cmp -s - $@ || echo "$(MODE) $(CFGFLAGS)" > $@
$(OUT)/profile.stamp: FORCE
	@mkdir -p $(OUT); echo "$(PROFILE)" | cmp -s - $@ || echo "$(PROFILE)" > $@
FORCE:

$(OUT)/%.o: %.c src/tk.h src/core/sys.h src/core/abi.h src/core/abi_tables.h src/net/net.h src/gui/themes_gen.h $(OUT)/mode.stamp
	@mkdir -p $(dir $@)
	clang $(KCFLAGS) -c $< -o $@

$(OUT)/BOOTX64.EFI: $(KOBJ) $(EFIOBJ)
	lld-link /subsystem:efi_application /entry:efi_main /nodefaultlib /fixed:no /base:0x140000000 /out:$@ $^

# legacy BIOS kernel: the same objects linked at a fixed 1 MiB base, flattened into a multiboot2 image (GRUB loads it)
$(OUT)/tkbios.exe: $(KOBJ) $(BIOSOBJ)
	lld-link /subsystem:native /entry:bios_entry /nodefaultlib /fixed /base:0x100000 /out:$@ $^

$(OUT)/tkkernel.bin: $(OUT)/tkbios.exe tools/pe2mb2.py
	python3 tools/pe2mb2.py $< $@

$(OUT)/root/bin/tkwall $(OUT)/root/bin/tksettings: userland/themes_gen.h

# tkinstall/tkupdate: https needs the static OpenSSL from build-deps (HAVE_TLS); without it only http works
TLSLIBS := $(wildcard $(DEPSDIR)/prefix/lib/libssl.a)
ifneq ($(TLSLIBS),)
$(OUT)/root/bin/tkinstall: userland/tkinstall.c $(DEPSDIR)/prefix/lib/libssl.a
	@mkdir -p $(dir $@)
	$(UCC) $(UCFLAGS) -DHAVE_TLS -I$(DEPSDIR)/prefix/include -o $@ $< -L$(DEPSDIR)/prefix/lib -lssl -lcrypto
endif

$(OUT)/root/bin/%: userland/%.c
	@mkdir -p $(dir $@)
	$(UCC) $(UCFLAGS) -o $@ $<
	@if [ -z "$(ALLOW_AVX)" ] && objdump -d $@ | grep -qE '\s(v[a-z0-9]+|andn|bextr|blsi|blsr|tzcnt|lzcnt|shlx|sarx|shrx|rorx|mulx|pdep|pext)\s'; then \
	  echo "error: $@ contains AVX/BMI instructions: this musl is built for x86-64-v3 (e.g. CachyOS) and would #UD on baseline CPUs/QEMU."; \
	  echo "       build with:  make UCC=\$$(scripts/build-musl.sh) ...   (or ALLOW_AVX=1 to ignore)"; rm -f $@; exit 1; fi

# initrd = [Alpine rootfs] + overlay + TinyKuznixOS programs.  Alpine's /sbin/init and /bin/busybox are never overwritten.
# GRUB images for BIOS installs to a hard disk (used by tkinstall)
$(OUT)/grub/core.img: scripts/build-grub-hdd.sh
	scripts/build-grub-hdd.sh $(OUT)/grub

# optional Alpine packages for the installer (empty PACKS = none, smallest image)
$(OUT)/packs/index: tools/mkpacks.py Makefile
	rm -rf $(OUT)/packs
	python3 tools/mkpacks.py --out $(OUT)/packs --alpine $(ALPINE_VERSION) $(PACKS)

PACKIDX := $(if $(strip $(PACKS)),$(OUT)/packs/index)

# payload carried by the live image (the installer's source; base initrd = the running initrd)
$(OUT)/payload.tar: $(OUT)/BOOTX64.EFI $(OUT)/tkkernel.bin $(OUT)/grub/core.img tools/mkpayload.py $(PACKIDX)
	python3 tools/mkpayload.py $@ $(VERSION) $(VARIANT) $(if $(PACKIDX),--packs $(OUT)/packs) BOOTX64.EFI=$(OUT)/BOOTX64.EFI \
	  tkkernel.bin=$(OUT)/tkkernel.bin boot.img=$(OUT)/grub/boot.img core.img=$(OUT)/grub/core.img

# initrd = [Alpine rootfs] + overlay + TinyKuznixOS programs.  Alpine's /sbin/init and /bin/busybox are never overwritten.
# initrd-base.tar is the installed system; initrd.tar (the live medium) additionally carries the installer payload.
$(OUT)/initrd-base.tar: $(addprefix $(OUT)/root/bin/,$(UPROGS)) $(shell find $(OVERLAY) -type f 2>/dev/null) $(wildcard $(DEPSROOT)/bin/busybox) tools/terminfo-install.sh tools/mkabitests.py Makefile $(OUT)/profile.stamp
	rm -rf $(OUT)/stage && mkdir -p $(OUT)/stage
	[ ! -d "$(DEPSROOT)" ] || cp -a "$(DEPSROOT)/." $(OUT)/stage/
	mkdir -p $(OUT)/stage/bin $(OUT)/stage/sbin $(OUT)/stage/usr/bin $(OUT)/stage/etc $(OUT)/stage/dev $(OUT)/stage/proc $(OUT)/stage/sys $(OUT)/stage/tmp $(OUT)/stage/run
	cp -a $(OVERLAY)/. $(OUT)/stage/
	tools/terminfo-install.sh $(OUT)/stage/usr/share/terminfo
	for f in $(FW); do [ -f "$(FWDIR)/$$f" ] || { echo "FW: $(FWDIR)/$$f not found"; exit 1; }; mkdir -p "$(OUT)/stage/lib/firmware/$$(dirname $$f)"; cp "$(FWDIR)/$$f" "$(OUT)/stage/lib/firmware/$$f"; done
	cp $(OUT)/root/bin/tkinit $(OUT)/stage/sbin/tkinit
	cp $(OUT)/root/bin/tksh $(OUT)/stage/bin/tksh
	cp $(OUT)/root/bin/tkabi $(OUT)/stage/usr/bin/
	python3 tools/mkabitests.py $(OUT)/stage/usr/share/abitests
	cp $(OUT)/root/bin/tkfetch $(OUT)/root/bin/tktest $(OUT)/root/bin/hello $(if $(filter desktop,$(MODE)),$(OUT)/root/bin/gfxdemo $(OUT)/root/bin/tksettings $(OUT)/root/bin/tkinstgui $(OUT)/root/bin/tklauncher $(if $(filter n,$(CONFIG_DESK_WALLPAPER)),,$(OUT)/root/bin/tkwall) $(if $(filter n,$(CONFIG_DESK_APPMENU)),,$(OUT)/root/bin/tkapps)) $(if $(filter n,$(CONFIG_SOUND)),,$(OUT)/root/bin/tkplay) $(OUT)/root/bin/tkinstall $(OUT)/root/bin/tkwifi $(OUT)/stage/usr/bin/
	$(if $(and $(filter desktop,$(MODE)),$(filter-out n,$(or $(CONFIG_DESK_WALLPAPER),y))),mkdir -p $(OUT)/stage/usr/share/wallpapers && cp assets/wallpapers/*.jpg $(OUT)/stage/usr/share/wallpapers/)
	$(if $(filter n,$(CONFIG_SOUND)),,mkdir -p $(OUT)/stage/usr/share/sounds && cp assets/sounds/*.wav $(OUT)/stage/usr/share/sounds/)
	$(if $(filter-out n,$(CONFIG_LINUX_GUI)),cp scripts/tkx $(OUT)/stage/usr/bin/tkx && chmod +x $(OUT)/stage/usr/bin/tkx && mkdir -p $(OUT)/stage/etc/X11/xorg.conf.d && cp assets/xorg-tk.conf $(OUT)/stage/etc/X11/xorg.conf.d/10-tinykuznix.conf)
	ln -sf tkinstall $(OUT)/stage/usr/bin/tkupdate
	printf 'mode=$(MODE)\ninit=/sbin/tkinit\n$(if $(PROFILE),profile=$(PROFILE)\n)' > $(OUT)/stage/etc/tk.conf
	printf 'version=$(VERSION)\nvariant=$(VARIANT)\n' > $(OUT)/stage/etc/tk-release
	# apk: package database, signing keys and the repositories (Alpine $(ALPINE_VERSION))
	mkdir -p $(OUT)/stage/etc/apk/keys $(OUT)/stage/lib/apk/db $(OUT)/stage/var/cache/apk $(OUT)/stage/etc/apk/cache
	printf 'https://dl-cdn.alpinelinux.org/alpine/v$(ALPINE_VERSION)/main\nhttps://dl-cdn.alpinelinux.org/alpine/v$(ALPINE_VERSION)/community\n' > $(OUT)/stage/etc/apk/repositories
	echo x86_64 > $(OUT)/stage/etc/apk/arch
	# tkbox stays (tkinit's boot units use its dhcp/ifconfig); its applets only fill the names busybox does not provide
	cp $(OUT)/root/bin/tkbox $(OUT)/stage/bin/tkbox
	for a in `$(OUT)/root/bin/tkbox --list`; do [ -e $(OUT)/stage/bin/$$a ] || [ -L $(OUT)/stage/bin/$$a ] || [ -e $(OUT)/stage/usr/bin/$$a ] || ln -sf tkbox $(OUT)/stage/bin/$$a; done
	# busybox's ifconfig reads /proc/net/dev and ioctls this kernel does not have: the kernel-specific tkbox versions win
	for a in ifconfig dhcp; do rm -f $(OUT)/stage/bin/$$a $(OUT)/stage/sbin/$$a $(OUT)/stage/usr/bin/$$a $(OUT)/stage/usr/sbin/$$a; ln -sf tkbox $(OUT)/stage/bin/$$a; done
	for a in reboot poweroff halt; do [ -e $(OUT)/stage/sbin/$$a ] || [ -L $(OUT)/stage/sbin/$$a ] || ln -sf ../bin/tkbox $(OUT)/stage/sbin/$$a; done
	# the default /bin/sh is tksh (busybox's ash stays reachable as `ash`; tksh hands scripts and -c to it, see userland/tksh.c)
	ln -sf tksh $(OUT)/stage/bin/sh
	printf 'hostname=tinykuznix\nbanner=1\nshell=/bin/tksh\n' > $(OUT)/stage/etc/tkinit.conf
	python3 tools/mkinitrd.py $(OUT)/stage $@

# the live medium also has every optional package unpacked, so nano/fastfetch work straight from the ISO; tkinstall removes the
# ones that were not selected again when it builds the installed system's initrd
$(OUT)/initrd.tar: $(OUT)/initrd-base.tar $(OUT)/payload.tar tools/mkinitrd.py $(PACKIDX)
	mkdir -p $(OUT)/stage/usr/share/tkinstall
	cp $(OUT)/payload.tar $(OUT)/stage/usr/share/tkinstall/payload.tar
	$(if $(PACKIDX),for f in $(OUT)/packs/*.tar; do tar -xpf $$f -C $(OUT)/stage --no-same-owner || exit 1; done)
	python3 tools/mkinitrd.py $(OUT)/stage $@

# update bundle for tkupdate: payload + base initrd, plus the <variant>.latest manifest the updater polls
$(OUT)/tinykuznixos-$(VARIANT)-$(ARCH).update.tar: $(OUT)/payload.tar $(OUT)/initrd-base.tar
	python3 tools/mkpayload.py $@ $(VERSION) $(VARIANT) --initrd $(OUT)/initrd-base.tar $(if $(PACKIDX),--packs $(OUT)/packs) \
	  BOOTX64.EFI=$(OUT)/BOOTX64.EFI tkkernel.bin=$(OUT)/tkkernel.bin boot.img=$(OUT)/grub/boot.img core.img=$(OUT)/grub/core.img
	printf 'version=%s\npayload=%s\nsha256=%s\n' $(VERSION) $(notdir $@) `sha256sum $@ | cut -d' ' -f1` > $(OUT)/$(VARIANT).latest

$(OUT)/tinykuznixos-$(ARCH).iso: $(OUT)/BOOTX64.EFI $(OUT)/tkkernel.bin $(OUT)/initrd.tar scripts/build-iso.sh
	scripts/build-iso.sh $(OUT)/BOOTX64.EFI $(OUT)/initrd.tar $@ $(OUT)/tkkernel.bin

run: iso
	scripts/run-qemu.sh $(OUT)/tinykuznixos-$(ARCH).iso

clean:
	rm -rf build
.PHONY: all iso update run clean menuconfig defconfig build-deps
endif # ARCH
