# ARCH=arm64 (initial, server only): builds the AArch64 UEFI stub build/arm64/BOOTAA64.EFI. See arch/arm64/README.md.
ifneq ($(MODE),server)
ifneq ($(MODE),)
$(error ARCH=arm64 supports MODE=server only)
endif
endif
all: $(OUT)/BOOTAA64.EFI
iso: $(OUT)/BOOTAA64.EFI
$(OUT)/boot.o: arch/arm64/boot.c
	@mkdir -p $(OUT)
	clang -target aarch64-unknown-windows -ffreestanding -fno-builtin -fno-stack-protector -mgeneral-regs-only -fshort-wchar -O2 -Wall -fno-asynchronous-unwind-tables -mno-outline-atomics $(EXTRA) -c $< -o $@
$(OUT)/BOOTAA64.EFI: $(OUT)/boot.o
	lld-link /subsystem:efi_application /machine:arm64 /entry:efi_main /nodefaultlib /fixed:no /out:$@ $<
run: $(OUT)/BOOTAA64.EFI
	scripts/run-qemu-arm64.sh $(OUT)/BOOTAA64.EFI
clean:
	rm -rf build
.PHONY: all iso run clean
