/* TinyKuznixOS i686 - boot path (server only, INITIAL): multiboot entry, own GDT/IDT, COM1 + VGA text console, PIC + PIT tick,
 * physical memory map + frame allocator, paging (4 MiB identity map), Linux i386 `int 0x80` syscall entry.  It ends in a
 * self-test and powers off.  Not yet ported: the portable kernel (tasks, user mode, ELF loader, VFS, drivers) - the existing
 * kernel is 64-bit only.  32-bit math only (no libgcc).  Tested under qemu-system-i386 -kernel.
 * Build: make ARCH=i686    Run: make ARCH=i686 run */
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;
#define NULL ((void *)0)
#define PAGE 4096u

void *memset(void *d, int c, u32 n) { u8 *p = d; while (n--) *p++ = (u8)c; return d; }
void *memcpy(void *d, const void *s, u32 n) { u8 *p = d; const u8 *q = s; while (n--) *p++ = *q++; return d; }

static inline void outb(u16 p, u8 v) { __asm__ volatile("outb %0,%1" ::"a"(v), "Nd"(p)); }
static inline void outw(u16 p, u16 v) { __asm__ volatile("outw %0,%1" ::"a"(v), "Nd"(p)); }
static inline u8 inb(u16 p) { u8 v; __asm__ volatile("inb %1,%0" : "=a"(v) : "Nd"(p)); return v; }

/* ---------------- consoles: COM1 (115200 8N1) and VGA text ---------------- */
static int vx, vy;
static volatile u16 *const vga = (volatile u16 *)0xB8000;
static void vga_putc(char c) {
    if (c == '\n') { vx = 0; vy++; }
    else if (c == '\r') vx = 0;
    else { vga[vy * 80 + vx] = (u16)(0x0700 | (u8)c); if (++vx == 80) { vx = 0; vy++; } }
    if (vy >= 25) {
        for (int i = 0; i < 24 * 80; i++) vga[i] = vga[i + 80];
        for (int i = 24 * 80; i < 25 * 80; i++) vga[i] = 0x0720;
        vy = 24;
    }
}
static void serial_init(void) {
    outb(0x3F9, 0); outb(0x3FB, 0x80); outb(0x3F8, 1); outb(0x3F9, 0); outb(0x3FB, 3); outb(0x3FA, 0xC7); outb(0x3FC, 3);
}
static void putc_(char c) {
    if (c == '\n') { while (!(inb(0x3FD) & 0x20)) {} outb(0x3F8, '\r'); }
    while (!(inb(0x3FD) & 0x20)) {}
    outb(0x3F8, (u8)c);
    vga_putc(c);
}
static void puts_(const char *s) { while (*s) putc_(*s++); }
static void putu(u32 v) { char t[12]; int i = 11; t[i] = 0; do { t[--i] = (char)('0' + v % 10); v /= 10; } while (v); puts_(t + i); }
static void puth(u32 v) { puts_("0x"); for (int i = 28; i >= 0; i -= 4) putc_("0123456789abcdef"[(v >> i) & 15]); }
static void ok(const char *s) { puts_("[  OK  ] "); puts_(s); puts_("\n"); }

/* ---------------- GDT ---------------- */
static u32 gdt[3][2];
static struct { u16 limit; u32 base; } __attribute__((packed)) gdtr;
static void gdt_init(void) {
    gdt[1][0] = 0x0000FFFF; gdt[1][1] = 0x00CF9A00;   /* ring-0 code, flat 4 GiB */
    gdt[2][0] = 0x0000FFFF; gdt[2][1] = 0x00CF9200;   /* ring-0 data */
    gdtr.limit = sizeof gdt - 1; gdtr.base = (u32)gdt;
    __asm__ volatile("lgdt %0\n ljmp $0x08, $1f\n 1: movw $0x10, %%ax\n movw %%ax, %%ds\n movw %%ax, %%es\n movw %%ax, %%fs\n movw %%ax, %%gs\n movw %%ax, %%ss"
                     ::"m"(gdtr) : "eax", "memory");
}

/* ---------------- IDT, PIC, PIT ---------------- */
struct idte { u16 lo; u16 sel; u8 zero, attr; u16 hi; } __attribute__((packed));
static struct idte idt[256];
static struct { u16 limit; u32 base; } __attribute__((packed)) idtr;
extern u32 isr_table[];
static void idt_set(int n, u32 h, u8 attr) { idt[n].lo = (u16)h; idt[n].hi = (u16)(h >> 16); idt[n].sel = 0x08; idt[n].zero = 0; idt[n].attr = attr; }
static void idt_init(void) {
    for (int i = 0; i < 48; i++) idt_set(i, isr_table[i], 0x8E);
    idt_set(0x80, isr_table[48], 0xEE);              /* int 0x80: callable from ring 3 */
    idtr.limit = sizeof idt - 1; idtr.base = (u32)idt;
    __asm__ volatile("lidt %0" ::"m"(idtr));
}
static void pic_pit_init(void) {
    outb(0x20, 0x11); outb(0xA0, 0x11); outb(0x21, 32); outb(0xA1, 40); outb(0x21, 4); outb(0xA1, 2); outb(0x21, 1); outb(0xA1, 1);
    outb(0x21, 0xFE); outb(0xA1, 0xFF);              /* only IRQ0 (timer) unmasked */
    outb(0x43, 0x34); outb(0x40, 11931 & 0xFF); outb(0x40, 11931 >> 8);   /* 1193182 / 11931 = 100 Hz */
}
static volatile u32 ticks;
static void power_off(void);

struct regs { u32 edi, esi, ebp, esp, ebx, edx, ecx, eax, int_no, err, eip, cs, eflags; };
void isr_c(struct regs *r) {
    if (r->int_no == 32) { ticks++; outb(0x20, 0x20); return; }
    if (r->int_no == 0x80) {                       /* Linux i386 ABI: eax = number, ebx, ecx, edx, esi, edi, ebp = args */
        switch (r->eax) {
        case 4: { const char *b = (const char *)r->ecx; u32 n = r->edx; if (r->ebx == 1 || r->ebx == 2) for (u32 i = 0; i < n; i++) putc_(b[i]); r->eax = n; break; } /* write */
        case 20: r->eax = 1; break;                /* getpid */
        case 1: puts_("exit("); putu(r->ebx); puts_(")\n"); power_off(); break;
        default: r->eax = (u32)-38; break;         /* -ENOSYS */
        }
        return;
    }
    u32 cr2; __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));
    puts_("\n*** exception "); putu(r->int_no); puts_(" err "); puth(r->err); puts_(" EIP "); puth(r->eip); puts_(" CR2 "); puth(cr2);
    puts_(" EFLAGS "); puth(r->eflags); puts_("\n");
    for (;;) __asm__ volatile("cli; hlt");
}

/* ---------------- multiboot memory map + frame allocator ---------------- */
struct mbi { u32 flags, mem_lower, mem_upper, boot_dev, cmdline, mods_count, mods_addr, syms[4], mmap_length, mmap_addr; };
struct region { u32 cur, end; };
static struct region regs[16];
static int nreg;
static u32 free_head, pages_free, pages_total;
extern char _end[];
static void *frame_alloc(void) {
    if (free_head) { u32 *p = (u32 *)free_head; free_head = *p; pages_free--; memset(p, 0, PAGE); return p; }
    for (int i = 0; i < nreg; i++)
        if (regs[i].cur + PAGE <= regs[i].end && regs[i].cur + PAGE > regs[i].cur) { void *p = (void *)regs[i].cur; regs[i].cur += PAGE; pages_free--; memset(p, 0, PAGE); return p; }
    return NULL;
}
static void frame_free(void *p) { *(u32 *)p = free_head; free_head = (u32)p; pages_free++; }
static void mem_init(struct mbi *m) {
    u32 floor = ((u32)_end + 0xFFF) & ~0xFFFu;
    if (floor < 0x100000) floor = 0x100000;
    if (!(m->flags & 64)) return;                      /* no memory map */
    for (u32 o = 0; o < m->mmap_length && nreg < 16;) {
        u32 *e = (u32 *)(m->mmap_addr + o);            /* size, base_lo, base_hi, len_lo, len_hi, type */
        o += e[0] + 4;
        if (e[5] != 1 || e[2] != 0) continue;          /* usable RAM below 4 GiB only */
        u32 a = e[1], len = e[4] ? 0xFFFFF000u - a : e[3], end = a + len;
        if (end < a) end = 0xFFFFF000u;
        if (a < floor) a = floor;
        if (end <= a + PAGE) continue;
        a = (a + 0xFFF) & ~0xFFFu; end &= ~0xFFFu;
        regs[nreg].cur = a; regs[nreg].end = end; pages_total += (end - a) / PAGE; nreg++;
    }
    pages_free = pages_total;
}

/* ---------------- paging: PSE, 4 MiB identity map of the whole 4 GiB (>= 3 GiB uncached for MMIO) ---------------- */
static u32 pd[1024] __attribute__((aligned(4096)));
static int paging_init(void) {
    u32 eax = 1, ebx, ecx, edx;
    __asm__ volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    if (!(edx & 8)) return 0;                          /* no PSE */
    for (u32 i = 0; i < 1024; i++) pd[i] = (i << 22) | 0x83 | (i >= 768 ? 0x18 : 0);   /* present, rw, 4 MiB page (+PWT|PCD) */
    u32 cr4; __asm__ volatile("mov %%cr4, %0" : "=r"(cr4)); cr4 |= 0x10; __asm__ volatile("mov %0, %%cr4" ::"r"(cr4));
    __asm__ volatile("mov %0, %%cr3" ::"r"((u32)pd));
    u32 cr0; __asm__ volatile("mov %%cr0, %0" : "=r"(cr0)); cr0 |= 0x80000000u; __asm__ volatile("mov %0, %%cr0" ::"r"(cr0));
    return 1;
}

static void power_off(void) {
    puts_("Powering off.\n");
    outw(0xB004, 0x2000); outw(0x604, 0x2000); outw(0x4004, 0x3400);   /* QEMU i440fx / q35 / VirtualBox ACPI shutdown */
    for (;;) __asm__ volatile("cli; hlt");
}

void kmain(u32 magic, struct mbi *mbi) {
    serial_init();
    for (int i = 0; i < 80 * 25; i++) vga[i] = 0x0720;
    puts_("\nTinyKuznixOS 0.2.0.beta4 - i686 boot path (initial, server)\n");
    if (magic != 0x2BADB002) { puts_("[ FAIL ] not booted by a multiboot loader\n"); power_off(); }
    gdt_init(); idt_init();
    ok("CPU: flat GDT + IDT (exceptions, IRQs, int 0x80)");
    ok("Serial: COM1 115200 8N1 + VGA text console");
    mem_init(mbi);
    puts_("         memory: "); putu(pages_total * 4 / 1024); puts_(" MB free for the frame allocator in "); putu((u32)nreg); puts_(" region(s)\n");
    u32 *a = frame_alloc(), *b = frame_alloc(); int good = a && b && a != b;
    if (good) { a[0] = 0x11223344; b[1023] = a[0] ^ 1; good = a[0] == 0x11223344 && b[1023] == (a[0] ^ 1); }
    if (good) { frame_free(a); u32 *c = frame_alloc(); good = c == a && c[0] == 0; frame_free(b); frame_free(c); }
    if (good && pages_free == pages_total) ok("Memory: frame allocator alloc/free self-test"); else puts_("[ FAIL ] frame allocator self-test\n");
    if (paging_init()) ok("Paging: PSE, 4 MiB identity map, MMIO window uncached"); else puts_("[ WARN ] no PSE: paging stays off\n");
    pic_pit_init();
    __asm__ volatile("sti");
    u32 t0 = ticks; while (ticks - t0 < 10) __asm__ volatile("hlt");
    ok("Timer: PIT 100 Hz interrupt tick (10 ticks seen)");
    u32 r; __asm__ volatile("int $0x80" : "=a"(r) : "a"(20));
    static const char msg[] = "         hello from int 0x80 (write)\n";
    u32 w; __asm__ volatile("int $0x80" : "=a"(w) : "a"(4), "b"(1), "c"(msg), "d"(sizeof msg - 1));
    if (r == 1 && w == sizeof msg - 1) ok("Syscall: Linux i386 int 0x80 entry (getpid, write)"); else puts_("[ FAIL ] int 0x80\n");
#ifdef FAULT_TEST
    __asm__ volatile("ud2");
#endif
    puts_("i686 boot path reached the end of the self-test.\n");
    power_off();
}
