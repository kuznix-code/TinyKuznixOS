# ARCH=i686 (initial, server only): builds build/i686/tkkernel.elf, a 32-bit multiboot kernel. See arch/i686/README.md.
ifneq ($(MODE),server)
ifneq ($(MODE),)
$(error ARCH=i686 supports MODE=server only)
endif
endif
I686CF := -target i686-unknown-none-elf -ffreestanding -fno-builtin -fno-stack-protector -mno-sse -mno-mmx -O2 -Wall -fno-pic -fno-asynchronous-unwind-tables $(EXTRA)
all: $(OUT)/tkkernel.elf
iso: $(OUT)/tkkernel.elf
$(OUT)/boot.o: arch/i686/boot.c
	@mkdir -p $(OUT)
	clang $(I686CF) -c $< -o $@
$(OUT)/entry.o: arch/i686/entry.S
	@mkdir -p $(OUT)
	clang $(I686CF) -c $< -o $@
$(OUT)/tkkernel.elf: $(OUT)/entry.o $(OUT)/boot.o arch/i686/link.ld
	ld.lld -m elf_i386 -T arch/i686/link.ld -o $@ $(OUT)/entry.o $(OUT)/boot.o
run: $(OUT)/tkkernel.elf
	scripts/run-qemu-i686.sh $(OUT)/tkkernel.elf
clean:
	rm -rf build
.PHONY: all iso run clean
