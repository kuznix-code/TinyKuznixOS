/* TinyKuznixOS arm64 - boot path (server only, INITIAL): UEFI entry -> ExitBootServices -> own stack, PL011 serial console,
 * ARM generic timer, physical memory map + frame allocator, own identity page tables (MMU takeover) and EL1 exception vectors.
 * It ends in a self-test and powers off.  Not yet ported: GIC + timer interrupts, scheduler, user mode (SVC ABI), VFS, drivers.
 * Independent of src/tk.h (x86-specific).  Tested under qemu-system-aarch64 -M virt (edk2); EL2-entered firmware is only
 * partly supported (MMU/vectors are skipped there).  Build: make ARCH=arm64   Run: make ARCH=arm64 run */
typedef unsigned long long u64;
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;
typedef void *(*fn)();
#define NULL ((void *)0)
#define PAGE 4096ULL

void *memset(void *d, int c, u64 n) { u8 *p = d; while (n--) *p++ = (u8)c; return d; }
void *memcpy(void *d, const void *s, u64 n) { u8 *p = d; const u8 *q = s; while (n--) *p++ = *q++; return d; }

/* ---------------- PL011 serial console ---------------- */
static u64 uart_base = 0x09000000ULL; /* QEMU virt; replaced by the device tree's arm,pl011 node when one is found */
static void uart_putc(char c) {
    volatile u32 *fr = (volatile u32 *)(uart_base + 0x18);
    if (c == '\n') { while (*fr & 0x20) {} *(volatile u32 *)uart_base = '\r'; }
    while (*fr & 0x20) {}                      /* TXFF */
    *(volatile u32 *)uart_base = (u8)c;
}
static void puts_(const char *s) { while (*s) uart_putc(*s++); }
static void putu(u64 v) { char t[24]; int i = 23; t[i] = 0; do { t[--i] = (char)('0' + v % 10); v /= 10; } while (v); puts_(t + i); }
static void puth(u64 v) { puts_("0x"); for (int i = 60; i >= 0; i -= 4) uart_putc("0123456789abcdef"[(v >> i) & 15]); }

/* ---------------- generic timer (polled counter) ---------------- */
static u64 cnt_freq;
static inline u64 cntpct(void) { u64 v; __asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(v)); return v; }
static u64 uptime_us(void) { return cntpct() * 1000000ULL / cnt_freq; }
static void udelay(u64 us) { u64 e = cntpct() + us * cnt_freq / 1000000ULL; while (cntpct() < e) __asm__ volatile("yield"); }

/* ---------------- minimal UEFI definitions ---------------- */
struct hdr { u64 sig; u32 rev, size, crc, res; };
struct cfgtab { u8 guid[16]; void *table; };
struct SysTab {
    struct hdr h; const u16 *vendor; u32 fwrev, pad;
    void *cin_h, *cin, *cout_h, *cout, *err_h, *err; u8 *rt; u8 *bs; u64 ncfg; struct cfgtab *cfg;
};
#define BS(st, i) (((fn *)((st)->bs + 24))[i])
#define RT(st, i) (((fn *)((st)->rt + 24))[i])
struct md { u32 type, pad; u64 phys, virt, pages, attr; };
static struct SysTab *g_st;
static u8 mmbuf[96 * 1024] __attribute__((aligned(16)));
static u64 mm_size, mm_dsz;

/* ---------------- device tree: find the PL011 ---------------- */
static u32 be32(const u8 *p) { return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static u64 be64(const u8 *p) { return (u64)be32(p) << 32 | be32(p + 4); }
static int has_str(const u8 *d, u32 len, const char *s) { /* NUL separated list contains s */
    for (u32 i = 0; i < len;) { int j = 0; while (s[j] && i + j < len && d[i + j] == (u8)s[j]) j++; if (!s[j] && !d[i + j]) return 1; while (i < len && d[i]) i++; i++; }
    return 0;
}
static int fdt_find_uart(const u8 *f) {
    if (be32(f) != 0xd00dfeed) return 0;
    const u8 *st = f + be32(f + 8), *strs = f + be32(f + 12);
    u32 off = 0, end = be32(f + 36);
    int depth = 0; u64 reg[16]; int comp[16], got[16];
    for (int i = 0; i < 16; i++) comp[i] = got[i] = 0;
    while (off < end) {
        u32 tok = be32(st + off); off += 4;
        if (tok == 1) { while (st[off]) off++; off = (off + 4) & ~3u; if (depth < 15) { depth++; comp[depth] = got[depth] = 0; } }
        else if (tok == 2) { if (comp[depth] && got[depth]) { uart_base = reg[depth]; return 1; } if (depth > 0) depth--; }
        else if (tok == 3) {
            u32 len = be32(st + off), nm = be32(st + off + 4); const u8 *d = st + off + 8; off += 8 + ((len + 3) & ~3u);
            const char *name = (const char *)strs + nm;
            if (name[0] == 'c' && name[1] == 'o' && name[2] == 'm' && name[3] == 'p' && has_str(d, len, "arm,pl011")) comp[depth] = 1;
            else if (name[0] == 'r' && name[1] == 'e' && name[2] == 'g' && !name[3] && len >= 8) { reg[depth] = len >= 16 ? be64(d) : be32(d); got[depth] = 1; }
        } else if (tok == 9) break;
    }
    return 0;
}

/* ---------------- physical memory: frame allocator ---------------- */
struct region { u64 cur, end; };
static struct region regs[64];
static int nreg;
static u64 free_head, pages_free, pages_total;
static void *frame_alloc(void) {
    if (free_head) { u64 *p = (u64 *)free_head; free_head = *p; pages_free--; memset(p, 0, PAGE); return p; }
    for (int i = 0; i < nreg; i++)
        if (regs[i].cur + PAGE <= regs[i].end) { void *p = (void *)regs[i].cur; regs[i].cur += PAGE; pages_free--; memset(p, 0, PAGE); return p; }
    return NULL;
}
static void frame_free(void *p) { *(u64 *)p = free_head; free_head = (u64)p; pages_free++; }

/* ---------------- MMU takeover (EL1): identity map, 1 GiB blocks ---------------- */
#define NORMAL 1
static u64 *l1;
extern void mmu_switch(u64 ttbr, u64 mair, u64 tcr);
__asm__(".text\n.global mmu_switch\nmmu_switch:\n"
        " mrs x3, sctlr_el1\n bic x4, x3, #1\n bic x4, x4, #4\n msr sctlr_el1, x4\n isb\n"      /* M=0, C=0 */
        " msr mair_el1, x1\n msr tcr_el1, x2\n msr ttbr0_el1, x0\n isb\n"
        " tlbi vmalle1\n dsb sy\n isb\n"
        " orr x3, x3, #1\n orr x3, x3, #4\n bic x3, x3, #(1<<19)\n msr sctlr_el1, x3\n isb\n ret\n");

static void mmu_setup(u64 maxaddr) {
    for (int i = 0; i < 512; i++) l1[i] = ((u64)i << 30) | (1ULL << 10) | (0ULL << 2) | 1 | (1ULL << 53) | (1ULL << 54); /* device nGnRnE, XN */
    for (u64 o = 0; o + mm_dsz <= mm_size; o += mm_dsz) {
        struct md *d = (struct md *)(mmbuf + o);
        if (d->type == 11 || d->type == 12 || d->type == 0) continue;   /* MMIO / reserved: stay device */
        u64 a = d->phys, e = d->phys + d->pages * PAGE;
        for (u64 g = a >> 30; g <= (e - 1) >> 30 && g < 512; g++)
            l1[g] = (g << 30) | (3ULL << 8) | (1ULL << 10) | (NORMAL << 2) | 1;                              /* normal WB, inner shareable */
    }
    u64 mmfr0; __asm__ volatile("mrs %0, id_aa64mmfr0_el1" : "=r"(mmfr0));
    u64 tcr = 25 | (1ULL << 8) | (1ULL << 10) | (3ULL << 12) | (1ULL << 23) | ((mmfr0 & 7) << 32);
    (void)maxaddr;
    mmu_switch((u64)l1, 0xFF00ULL, tcr);   /* attr0 = device-nGnRnE, attr1 = normal write-back */
}

/* ---------------- exception vectors ---------------- */
struct frame { u64 x[31]; u64 elr, spsr, esr, far, pad; };
static volatile u64 svc_count;
void exc_c(struct frame *f, u64 type) {
    u64 ec = f->esr >> 26;
    if (ec == 0x15) { svc_count++; return; }       /* SVC from AArch64: ELR already points past it */
    puts_("\n*** exception type "); putu(type); puts_(" EC "); puth(ec); puts_(" ESR "); puth(f->esr);
    puts_("\n    ELR "); puth(f->elr); puts_(" FAR "); puth(f->far); puts_(" SPSR "); puth(f->spsr); puts_("\n");
    for (;;) __asm__ volatile("wfe");
}
extern char vectors[];
__asm__(".text\n.balign 0x800\n.global vectors\nvectors:\n"
#define V(n) ".balign 0x80\n sub sp, sp, #288\n stp x0, x1, [sp]\n mov x0, #" #n "\n b exc_common\n"
        V(0) V(1) V(2) V(3) V(4) V(5) V(6) V(7) V(8) V(9) V(10) V(11) V(12) V(13) V(14) V(15)
        ".balign 0x80\nexc_common:\n"
        " stp x2, x3, [sp, #16]\n stp x4, x5, [sp, #32]\n stp x6, x7, [sp, #48]\n stp x8, x9, [sp, #64]\n stp x10, x11, [sp, #80]\n"
        " stp x12, x13, [sp, #96]\n stp x14, x15, [sp, #112]\n stp x16, x17, [sp, #128]\n stp x18, x19, [sp, #144]\n stp x20, x21, [sp, #160]\n"
        " stp x22, x23, [sp, #176]\n stp x24, x25, [sp, #192]\n stp x26, x27, [sp, #208]\n stp x28, x29, [sp, #224]\n str x30, [sp, #240]\n"
        " mov x1, x0\n mrs x2, elr_el1\n mrs x3, spsr_el1\n stp x2, x3, [sp, #248]\n mrs x2, esr_el1\n mrs x3, far_el1\n stp x2, x3, [sp, #264]\n"
        " mov x0, sp\n bl exc_c\n"
        " ldp x2, x3, [sp, #248]\n msr elr_el1, x2\n msr spsr_el1, x3\n"
        " ldp x2, x3, [sp, #16]\n ldp x4, x5, [sp, #32]\n ldp x6, x7, [sp, #48]\n ldp x8, x9, [sp, #64]\n ldp x10, x11, [sp, #80]\n"
        " ldp x12, x13, [sp, #96]\n ldp x14, x15, [sp, #112]\n ldp x16, x17, [sp, #128]\n ldp x18, x19, [sp, #144]\n ldp x20, x21, [sp, #160]\n"
        " ldp x22, x23, [sp, #176]\n ldp x24, x25, [sp, #192]\n ldp x26, x27, [sp, #208]\n ldp x28, x29, [sp, #224]\n ldr x30, [sp, #240]\n"
        " ldp x0, x1, [sp]\n add sp, sp, #288\n eret\n");

/* run fn on a new stack (never returns) */
extern void run_on_stack(void (*f)(void), u64 top);
__asm__(".text\n.global run_on_stack\nrun_on_stack:\n mov sp, x1\n br x0\n");

/* ---------------- kernel main (after ExitBootServices) ---------------- */
static void ok(const char *s) { puts_("[  OK  ] "); puts_(s); puts_("\n"); }
static void power_off(void) {
    puts_("Powering off.\n");
    ((void (*)(u32, u64, u64, void *))RT(g_st, 10))(2, 0, 0, NULL);     /* UEFI ResetSystem(Shutdown) */
    register u64 x0 __asm__("x0") = 0x84000008ULL;                      /* PSCI SYSTEM_OFF */
    __asm__ volatile("hvc #0" : "+r"(x0));
    for (;;) __asm__ volatile("wfi");
}
static u64 g_el;
static void kmain(void) {
    puts_("\nTinyKuznixOS 0.2.0.beta5 - arm64 boot path (initial, server)\n");
    cnt_freq = 0; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(cnt_freq));
    if (!cnt_freq) cnt_freq = 62500000;
    ok("Serial: PL011 console"); puts_("         uart "); puth(uart_base); puts_(", running at EL"); putu(g_el); puts_("\n");
    puts_("         timer "); putu(cnt_freq); puts_(" Hz");
    u64 t0 = uptime_us(); udelay(20000); u64 dt = uptime_us() - t0;
    puts_(", udelay(20000) took "); putu(dt); puts_(" us\n");
    if (dt < 19000 || dt > 60000) puts_("[ WARN ] timer calibration looks off\n"); else ok("Timer: generic timer counter");
    puts_("         memory: "); putu(pages_total * 4 / 1024); puts_(" MB free for the frame allocator in "); putu(nreg); puts_(" region(s)\n");
    u64 *a = frame_alloc(), *b = frame_alloc(); a[0] = 0x1122334455667788ULL; b[511] = a[0] ^ 1;
    int good = a && b && a != b && a[0] == 0x1122334455667788ULL && b[511] == (a[0] ^ 1);
    frame_free(a); u64 *c = frame_alloc(); good = good && c == a && c[0] == 0; frame_free(b); frame_free(c);
    if (good && pages_free == pages_total) ok("Memory: frame allocator alloc/free self-test"); else puts_("[ FAIL ] frame allocator self-test\n");
    if (g_el == 1) {
        u64 n0 = svc_count; __asm__ volatile("svc #0");
        if (svc_count == n0 + 1) ok("Traps: EL1 exception vectors (SVC round trip)"); else puts_("[ FAIL ] SVC did not return\n");
        u64 ttbr, sctlr; __asm__ volatile("mrs %0, ttbr0_el1" : "=r"(ttbr)); __asm__ volatile("mrs %0, sctlr_el1" : "=r"(sctlr));
        if ((ttbr & ~1ULL) == (u64)l1 && (sctlr & 5) == 5) ok("MMU: own identity page tables active (1 GiB blocks, MMU+D-cache on)"); else puts_("[ FAIL ] MMU takeover\n");
#ifdef FAULT_TEST
        __asm__ volatile("brk #0");
#endif
    } else puts_("[ WARN ] not at EL1: MMU takeover and vectors skipped\n");
    puts_("arm64 boot path reached the end of the self-test.\n");
    power_off();
}

/* ---------------- UEFI entry ---------------- */
static const u8 DTB_GUID[16] = {0xd5, 0x21, 0xb6, 0xb1, 0x9c, 0xf1, 0xa5, 0x41, 0x83, 0x0b, 0xd9, 0x15, 0x2c, 0x69, 0xaa, 0xe0};
u64 efi_main(void *image, struct SysTab *st) {
    g_st = st;
    for (u64 i = 0; i < st->ncfg; i++) {
        int m = 1; for (int k = 0; k < 16; k++) if (st->cfg[i].guid[k] != DTB_GUID[k]) m = 0;
        if (m) fdt_find_uart(st->cfg[i].table);
    }
    u64 el; __asm__ volatile("mrs %0, CurrentEL" : "=r"(el)); g_el = el >> 2;
    /* allocate what we need while boot services still exist: kernel stack (256 KiB) and the L1 page table */
    u64 (*alloc)(u32, u32, u64, u64 *) = (void *)BS(st, 2);
    u64 stack = 0, tbl = 0;
    if (alloc(0, 2 /* LoaderData */, 64, &stack) || alloc(0, 2, 1, &tbl)) return 1;
    l1 = (u64 *)tbl; memset(l1, 0, PAGE);
    /* leave boot services: the memory map key must be current */
    u64 key = 0, dsz = 0; u32 ver = 0, sz;
    u64 (*getmap)(u64 *, void *, u64 *, u64 *, u32 *) = (void *)BS(st, 4);
    u64 (*ebs)(void *, u64) = (void *)BS(st, 26);
    for (int tries = 0; tries < 4; tries++) {
        u64 s = sizeof mmbuf;
        if (getmap(&s, mmbuf, &key, &dsz, &ver)) return 1;
        mm_size = s; mm_dsz = dsz; (void)sz;
        if (ebs(image, key) == 0) goto left;
    }
    return 1;
left:
    /* frame pool: conventional memory only (the loader's own image/stack/page table are LoaderCode/LoaderData, never in it) */
    for (u64 o = 0; o + mm_dsz <= mm_size && nreg < 64; o += mm_dsz) {
        struct md *d = (struct md *)(mmbuf + o);
        if (d->type != 7 || d->pages < 2) continue;
        u64 a = d->phys; if (a == 0) a += PAGE;            /* never hand out physical page 0 */
        regs[nreg].cur = a; regs[nreg].end = d->phys + d->pages * PAGE; pages_total += (regs[nreg].end - a) / PAGE; nreg++;
    }
    pages_free = pages_total;
    if (g_el == 1) {
        extern char vectors[]; __asm__ volatile("msr vbar_el1, %0; isb" ::"r"(vectors));
        mmu_setup(0);
    }
    run_on_stack(kmain, stack + 64 * PAGE);
    return 0;
}
