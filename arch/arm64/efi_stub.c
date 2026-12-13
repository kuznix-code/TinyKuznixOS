/* TinyKuznixOS arm64 - INITIAL port: a freestanding AArch64 UEFI application (server only).
 * It proves the toolchain, PE/COFF packaging and firmware interface work on arm64: it prints a banner, firmware vendor and the
 * RAM found in the UEFI memory map, then waits and powers off.  The real kernel (MMU, exceptions/SVC, GIC, generic timer,
 * PL011, asm-generic syscall table, AArch64 ELF loader) is NOT ported yet - see docs/PORTING.md.
 * Deliberately independent of src/tk.h (which is x86-specific).  Build: make ARCH=arm64   Run: make ARCH=arm64 run */
typedef unsigned long long u64;
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;
typedef void *(*fn)();

struct hdr { u64 sig; u32 rev, size, crc, res; };
struct ConOut { fn reset; u64 (*out)(struct ConOut *, const u16 *); };
struct SysTab {
    struct hdr h; const u16 *vendor; u32 fwrev, pad;
    void *cin_h, *cin; void *cout_h; struct ConOut *cout; void *err_h, *err; u8 *rt; u8 *bs;
};
#define BS(i) (((fn *)(st->bs + 24))[i])
#define RT(i) (((fn *)(st->rt + 24))[i])

static struct SysTab *st;

static void puts16(const char *s) {
    u16 b[128]; int n = 0;
    for (; *s; s++) {
        if (*s == '\n') b[n++] = '\r';
        b[n++] = (u8)*s;
        if (n > 120) { b[n] = 0; st->cout->out(st->cout, b); n = 0; }
    }
    b[n] = 0; st->cout->out(st->cout, b);
}
static void putu(u64 v) {
    char t[24]; int i = 23; t[i] = 0;
    do { t[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    puts16(t + i);
}
static void puts16w(const u16 *w) { st->cout->out(st->cout, w); }

struct md { u32 type, pad; u64 phys, virt, pages, attr; };
static u8 mmbuf[64 * 1024] __attribute__((aligned(16)));

u64 efi_main(void *image, struct SysTab *systab) {
    (void)image; st = systab;
    puts16("\nTinyKuznixOS 0.2.0.beta1 - arm64 (initial UEFI stub, server)\n");
    puts16("firmware: "); puts16w(st->vendor); puts16(" rev "); putu(st->fwrev); puts16("\n");
    u64 sz = sizeof mmbuf, key = 0, dsz = 0; u32 ver = 0;
    u64 (*getmap)(u64 *, void *, u64 *, u64 *, u32 *) = (void *)BS(4);
    if (getmap(&sz, mmbuf, &key, &dsz, &ver) == 0 && dsz) {
        u64 conv = 0, total = 0;
        for (u64 o = 0; o + dsz <= sz; o += dsz) {
            struct md *d = (struct md *)(mmbuf + o);
            total += d->pages;
            if (d->type == 7) conv += d->pages;       /* EfiConventionalMemory */
        }
        puts16("memory map: "); putu(sz / dsz); puts16(" regions, "); putu(conv * 4 / 1024); puts16(" MB conventional of ");
        putu(total * 4 / 1024); puts16(" MB described\n");
    } else puts16("memory map: unavailable\n");
    puts16("kernel: not ported to arm64 yet (see docs/PORTING.md). Powering off in 5 s.\n");
    ((u64 (*)(u64))BS(28))(5000000);                  /* Stall(us) */
    ((void (*)(u32, u64, u64, void *))RT(10))(2, 0, 0, (void *)0); /* ResetSystem(EfiResetShutdown) */
    return 0;
}
