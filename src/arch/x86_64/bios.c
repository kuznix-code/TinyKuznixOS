/* TinyKuznixOS - legacy BIOS entry.  GRUB (i386-pc, multiboot2) loads this kernel at 0x100000 in 32-bit protected
 * mode.  The stub below builds identity page tables for the first 4 GiB, enters long mode and calls bios_main(),
 * which converts the multiboot2 information into the same `struct bootinfo` the UEFI loader produces, then runs the
 * normal kernel (kmain).  The image is the same PE object code, linked at a fixed base and flattened by
 * tools/pe2mb2.py (which also prepends the multiboot2 header). */
#include "../../tk.h"

extern struct bootinfo tk_bi;
#define bi tk_bi
extern u8 *tk_boot_kstack;
void tk_time_init(u64 epoch, u64 tsc);
u64 tk_days_from_civil(s64 y, u32 m, u32 d);
void tk_add_free_range(u64 s, u64 e);
void tk_call_on_stack(void (*fn)(struct bootinfo *), struct bootinfo *arg, void *stack_top);
__attribute__((noreturn)) void kmain(struct bootinfo *);

u32 bios_mbi;
u64 bios_pt[512 * 6] __attribute__((aligned(4096)));  /* PML4, PDPT, 4 x PD (2 MiB pages, 4 GiB) */
u8 bios_stack[16384] __attribute__((aligned(16)));

__asm__(".text\n"
        ".code32\n"
        ".globl bios_entry\n"
        "bios_entry:\n"
        " cli\n"
        " cmpl $0x36d76289, %eax\n"
        " jne 9f\n"
        " movl %ebx, bios_mbi\n"
        " movl $(bios_stack+16384), %esp\n"
        " cld\n"
        " movl $bios_pt, %edi\n"            /* clear PML4 + PDPT */
        " xorl %eax, %eax\n"
        " movl $2048, %ecx\n"
        " rep stosl\n"
        " movl $(bios_pt+4096), %eax\n"
        " orl $3, %eax\n"
        " movl %eax, bios_pt\n"             /* PML4[0] = PDPT */
        " xorl %ecx, %ecx\n"
        "1: movl %ecx, %eax\n"               /* PDPT[i] = PD_i */
        " shll $12, %eax\n"
        " addl $(bios_pt+8192), %eax\n"
        " orl $3, %eax\n"
        " movl %eax, (bios_pt+4096)(,%ecx,8)\n"
        " movl $0, (bios_pt+4100)(,%ecx,8)\n"
        " incl %ecx\n"
        " cmpl $4, %ecx\n"
        " jb 1b\n"
        " xorl %ecx, %ecx\n"
        "2: movl %ecx, %eax\n"               /* PD[j] = j * 2 MiB, present|rw|ps */
        " shll $21, %eax\n"
        " orl $0x83, %eax\n"
        " movl %eax, (bios_pt+8192)(,%ecx,8)\n"
        " movl $0, (bios_pt+8196)(,%ecx,8)\n"
        " incl %ecx\n"
        " cmpl $2048, %ecx\n"
        " jb 2b\n"
        " movl $bios_pt, %eax\n"
        " movl %eax, %cr3\n"
        " movl $0x620, %eax\n"               /* PAE | OSFXSR | OSXMMEXCPT */
        " movl %eax, %cr4\n"
        " movl $0xC0000080, %ecx\n"
        " rdmsr\n"
        " orl $0x900, %eax\n"                /* LME | NXE */
        " wrmsr\n"
        " lgdt bios_gdtr\n"
        " movl $0x80010023, %eax\n"          /* PG | WP | NE | MP | PE */
        " movl %eax, %cr0\n"
        " ljmpl $0x08, $bios_long\n"
        "9: hlt\n"
        " jmp 9b\n"
        ".balign 8\n"
        "bios_gdt:\n"
        " .quad 0\n"
        " .quad 0x00AF9A000000FFFF\n"        /* 0x08 64-bit code */
        " .quad 0x00CF92000000FFFF\n"        /* 0x10 data */
        "bios_gdtr:\n"
        " .word 23\n"
        " .long bios_gdt\n"
        ".code64\n"
        "bios_long:\n"
        " movw $0x10, %ax\n"
        " movw %ax, %ds\n"
        " movw %ax, %es\n"
        " movw %ax, %ss\n"
        " xorl %eax, %eax\n"
        " movw %ax, %fs\n"
        " movw %ax, %gs\n"
        " leaq bios_stack+16384(%rip), %rsp\n"
        " movl bios_mbi(%rip), %ecx\n"
        " subq $32, %rsp\n"
        " call bios_main\n"
        "8: hlt\n"
        " jmp 8b\n");

/* ---- COM1 breadcrumbs (before the kernel's own serial driver is up) ---- */
static void dbg(const char *s) {
    for (; *s; s++) {
        if (*s == '\n') outb(0x3F8, '\r');
        outb(0x3F8, *s);
    }
}

/* ---- power / reset (no ACPI: emulator shutdown ports, then 8042 / reset-control reset) ---- */
void tk_poweroff(int reboot) {
    if (!reboot) {
        outw(0x604, 0x2000);   /* QEMU q35 / ACPI */
        outw(0x604, 0x3400);   /* ACPI PM1a_CNT: SLP_TYP=5 (S5) + SLP_EN, QEMU i440fx / Bochs */
        outw(0xB004, 0x2000);  /* QEMU i440fx / Bochs */
        outw(0x4004, 0x3400);  /* VirtualBox */
        for (const char *s = "Shutdown"; *s; s++) outb(0x8900, *s); /* Bochs / old QEMU */
    }
    outb(0x64, 0xFE);          /* 8042 pulse reset line */
    outb(0xCF9, 0x06);         /* reset control register */
    tk_halt();
}

void efi_map_runtime(void (*fn)(u64, u64)) { (void)fn; } /* nothing to keep mapped on BIOS */

/* ---- CMOS RTC ---- */
static u8 cmos(u8 r) { outb(0x70, r); return inb(0x71); }
static u64 rtc_epoch(void) {
    for (int i = 0; i < 100000 && (cmos(0x0A) & 0x80); i++) {}
    u8 sec = cmos(0), min = cmos(2), hr = cmos(4), day = cmos(7), mon = cmos(8), yr = cmos(9), b = cmos(0x0B);
    if (!(b & 4)) { /* BCD */
        sec = (sec & 15) + (sec >> 4) * 10; min = (min & 15) + (min >> 4) * 10;
        hr = ((hr & 0x7F) & 15) + (((hr & 0x7F) >> 4) * 10) + (hr & 0x80);
        day = (day & 15) + (day >> 4) * 10; mon = (mon & 15) + (mon >> 4) * 10; yr = (yr & 15) + (yr >> 4) * 10;
    }
    if (!(b & 2) && (hr & 0x80)) hr = ((hr & 0x7F) % 12) + 12; /* 12h clock, PM */
    if (mon < 1 || mon > 12 || day < 1 || day > 31) return 0;
    return tk_days_from_civil(2000 + yr, mon, day) * 86400 + hr * 3600 + min * 60 + sec;
}

/* ---- TSC calibration with PIT channel 2 (about 50 ms) ---- */
static u64 tsc_per_ms(void) {
    outb(0x61, (inb(0x61) & 0xFC) | 1);   /* gate on, speaker off */
    outb(0x43, 0xB0);                     /* ch2, lo/hi, mode 0 */
    outb(0x42, 59659 & 0xFF);
    outb(0x42, 59659 >> 8);
    u64 t0 = rdtsc();
    for (u32 i = 0; i < 50000000 && !(inb(0x61) & 0x20); i++) {}
    u64 t1 = rdtsc();
    u64 v = (t1 - t0) / 50;
    return v ? v : 2000000;
}

/* ---- multiboot2 ---- */
struct mb_tag { u32 type, size; };
struct mb_mmap { u64 addr, len; u32 type, zero; };

static struct { u64 s, e; } excl[4];
static int nexcl;

/* add [s,e) to the frame pool minus the reserved ranges */
static void add_free(u64 s, u64 e) {
    for (int i = 0; i < nexcl; i++) {
        if (e <= excl[i].s || s >= excl[i].e) continue;
        if (s < excl[i].s) add_free(s, excl[i].s);
        if (e > excl[i].e) add_free(excl[i].e, e);
        return;
    }
    tk_add_free_range(s, e);
}

void bios_main(u32 mbi_addr) {
    dbg("TinyKuznixOS BIOS loader\n");
    u8 *mbi = (u8 *)(u64)mbi_addr;
    u32 total = *(u32 *)mbi;
    u64 mod_s = 0, mod_e = 0;
    struct mb_mmap mm[128];
    int nmm = 0;
    u64 ram = 0;

    for (u8 *p = mbi + 8; p < mbi + total;) {
        struct mb_tag *t = (struct mb_tag *)p;
        if (t->type == 0) break;
        if (t->type == 1) { strncpy0(bi.cmdline, (char *)(p + 8), sizeof bi.cmdline); }
        else if (t->type == 3 && !mod_s) { mod_s = *(u32 *)(p + 8); mod_e = *(u32 *)(p + 12); }
        else if (t->type == 6) {
            u32 esz = *(u32 *)(p + 8);
            for (u8 *q = p + 16; q + esz <= p + t->size && nmm < 128; q += esz) {
                struct mb_mmap *m = (struct mb_mmap *)q;
                if (m->type == 1) { mm[nmm++] = *m; ram += m->len; }
            }
        } else if (t->type == 8) {
            u8 fbtype = p[29];
            bi.fb_base = *(u64 *)(p + 8);
            bi.fb_stride = *(u32 *)(p + 16) / 4;
            bi.fb_w = *(u32 *)(p + 20);
            bi.fb_h = *(u32 *)(p + 24);
            if (fbtype == 1 && p[28] == 32) bi.fb_bgr = p[32] == 16; /* red field at bit 16 = BGRX byte order */
            else if (fbtype != 1 || p[28] != 32) { bi.fb_base = 0; bi.fb_w = bi.fb_h = 0; } /* text mode / unsupported depth */
        }
        p += (t->size + 7) & ~7u;
    }
    if (!nmm) { dbg("no memory map\n"); for (;;) tk_halt(); }
    bi.ram_bytes = ram;
    bi.boot_bios = 1;
    bi.image_base = 0x100000;
    bi.image_size = 0x100000;
    bi.tsc_per_ms = tsc_per_ms();
    u64 epoch = rtc_epoch();

    /* reserved: our own image (1 MiB window), the multiboot info, the initrd module */
    excl[nexcl].s = 0x100000; excl[nexcl].e = 0x200000; nexcl++;
    excl[nexcl].s = (u64)mbi & ~4095ULL; excl[nexcl].e = ((u64)mbi + total + 4095) & ~4095ULL; nexcl++;
    if (mod_s) { excl[nexcl].s = mod_s & ~4095ULL; excl[nexcl].e = (mod_e + 4095) & ~4095ULL; nexcl++; }

    tk_time_init(epoch, rdtsc());
    for (int i = 0; i < nmm; i++) add_free(mm[i].addr, mm[i].addr + mm[i].len);

    /* the biggest free region becomes the main pool (kernel heap at its start); the first 96 KiB hold the stacks */
    /* only memory below 4 GiB is mapped at this point, so the pool must come from there */
    const u64 G4 = 1ULL << 32;
    int best = -1;
    u64 bestsz = 0;
    for (u32 i = 0; i < bi.nreg; i++) {
        u64 b = bi.reg[i].base, e = b + bi.reg[i].pages * 4096;
        if (b >= G4) continue;
        u64 sz = (e > G4 ? G4 : e) - b;
        if (sz > bestsz) { best = i; bestsz = sz; }
    }
    if (best < 0 || bestsz < 12 * 1024 * 1024) { dbg("not enough free memory below 4 GiB (need ~12 MiB contiguous)\n"); for (;;) tk_halt(); }
    u64 base = bi.reg[best].base, pages = bestsz / 4096;
    if (bi.reg[best].base + bi.reg[best].pages * 4096 > G4 && bi.nreg < BI_MAXREG) {
        bi.reg[bi.nreg].base = G4;
        bi.reg[bi.nreg].pages = (bi.reg[best].base + bi.reg[best].pages * 4096 - G4) / 4096;
        bi.nreg++;
    }
    bi.reg[best] = bi.reg[--bi.nreg];
    tk_boot_kstack = (u8 *)base;              /* first 32 KiB: syscall/exception stack */
    u8 *main_stack = (u8 *)base + 32768;      /* next 64 KiB: kernel main stack */
    u64 isz = mod_s ? mod_e - mod_s : 0;
    u64 off = 98304;
    if (pages * 4096 < off + isz + 8 * 1024 * 1024) { dbg("not enough free memory for the initrd\n"); for (;;) tk_halt(); }
    /* GRUB often parks the module inside the user window (which the kernel never maps): copy it into the pool */
    bi.initrd = (u8 *)(base + off);
    bi.initrd_size = isz;
    if (isz) memcpy(bi.initrd, (void *)mod_s, isz);
    else dbg("no initrd module\n");
    off += (isz + 4095) & ~4095ULL;
    bi.pool_base = base + off;
    bi.pool_pages = pages - off / 4096;
    /* the module and the multiboot info are no longer needed: give that memory back */
    nexcl = 0;
    if (mod_s) tk_add_free_range(mod_s & ~4095ULL, (mod_e + 4095) & ~4095ULL);
    tk_add_free_range((u64)mbi & ~4095ULL, ((u64)mbi + total + 4095) & ~4095ULL);
    tk_call_on_stack(kmain, &bi, main_stack + 65536);
    for (;;) __asm__ volatile("hlt");
}
