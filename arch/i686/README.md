# i686 port (initial - boot path only, server only)

`make ARCH=i686` builds `build/i686/tkkernel.elf` (`entry.S`, `boot.c`, `link.ld`; independent of the 64-bit `src/tk.h`), a 32-bit
multiboot kernel. `make ARCH=i686 run` boots it under `qemu-system-i386 -kernel` (`apt install qemu-system-x86`); GRUB's `multiboot`
command loads the same file on real machines.

Implemented (verified under QEMU):
- multiboot entry, own flat GDT, IDT with exception / IRQ / `int 0x80` stubs and a register-dumping exception handler
- COM1 115200 8N1 serial console + VGA text console (scrolling)
- 8259 PIC remap + 8254 PIT 100 Hz tick (interrupt driven)
- multiboot memory map + frame allocator (alloc/free self-test)
- paging with PSE: 4 MiB identity map of 4 GiB, addresses >= 3 GiB uncached
- Linux i386 syscall ABI entry via `int 0x80` (getpid, write, exit as a smoke test)
- power off via the QEMU/ACPI shutdown ports

Not done: tasks/scheduler, ring-3 user mode (GDT user segments, TSS), an i386 ELF loader, VFS/initrd, drivers (PCI, disk, NIC,
keyboard), SMP, 4 KiB page-granular memory management, real-hardware testing, and an i686 musl userland. The portable kernel
sources are 64-bit only today. See [docs/PORTING.md](../../docs/PORTING.md). Alpine rootfs: `scripts/fetch-rootfs.sh i686`.
