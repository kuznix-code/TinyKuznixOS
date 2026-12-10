/* TinyKuznixOS - PCI configuration space access (mechanism #1) */
#include "../tk.h"

u32 pci_read32(int bus, int dev, int fn, int off) {
    outl(0xCF8, 0x80000000u | ((u32)bus << 16) | ((u32)dev << 11) | ((u32)fn << 8) | ((u32)off & 0xFC));
    return inl(0xCFC);
}
void pci_write32(int bus, int dev, int fn, int off, u32 v) {
    outl(0xCF8, 0x80000000u | ((u32)bus << 16) | ((u32)dev << 11) | ((u32)fn << 8) | ((u32)off & 0xFC));
    outl(0xCFC, v);
}
void pci_init(void) {}

/* Identity-map a memory BAR for the kernel. BARs above the kernel's 512 GiB identity map (64-bit windows placed by
 * firmware) are moved to `fallback` in the 32-bit PCI hole. Returns 0 and sets *base_out, or -1 if the BAR is unusable. */
int pci_map_bar_low(int b, int d, int f, int bar, u64 size, u64 fallback, u64 *base_out) {
    int off = 0x10 + bar * 4;
    u32 lo = pci_read32(b, d, f, off);
    if (lo & 1) return -1; /* I/O BAR */
    u64 base = lo & ~0xFULL;
    int is64 = ((lo >> 1) & 3) == 2;
    if (is64) base |= (u64)pci_read32(b, d, f, off + 4) << 32;
    if (!base) return -1;
    if (base + size > (512ULL << 30)) {
        base = fallback;
        pci_write32(b, d, f, 4, pci_read32(b, d, f, 4) & ~6u);
        pci_write32(b, d, f, off, (u32)base | (lo & 0xF));
        if (is64) pci_write32(b, d, f, off + 4, 0);
    }
    pci_write32(b, d, f, 4, pci_read32(b, d, f, 4) | 6);
    vm_map_mmio(base, size);
    *base_out = base;
    return 0;
}
