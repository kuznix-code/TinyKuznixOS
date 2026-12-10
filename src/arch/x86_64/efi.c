/* TinyKuznixOS - UEFI entry: gathers boot info, loads initrd.tar from the ESP, exits boot services */
#include "../../tk.h"

typedef u64 UINTN;
typedef void *EFI_HANDLE;
typedef u16 CHAR16;
typedef struct { u32 a; u16 b, c; u8 d[8]; } EFI_GUID;

struct SystemTable {
    u8 hdr[24];
    CHAR16 *vendor;
    u32 rev, pad;
    void *conin_h, *conin, *conout_h;
    struct { void *reset; u64 (*out)(void *, CHAR16 *); } *conout;
    void *stderr_h, *stderr_;
    void **rt;
    void **bs_hdr; /* BootServices: header (24 bytes) then function pointers */
};

#define EFIAPI __attribute__((ms_abi))
typedef u64 (EFIAPI *fn1)(u64);
static struct SystemTable *ST;
static u64 *BS; /* function table after the 24-byte header */
static u64 *RT;

#define BS_ALLOCPAGES 2
#define BS_GETMEMMAP 4
#define BS_HANDLEPROTO 16
#define BS_EXITBS 26
#define BS_STALL 28
#define BS_LOCATEPROTO 37

static void say(const char *s) {
    CHAR16 b[2];
    for (; *s; s++) {
        if (*s == '\n') { b[0] = '\r'; b[1] = 0; ST->conout->out(ST->conout, b); }
        b[0] = (u8)*s; b[1] = 0;
        ST->conout->out(ST->conout, b);
    }
}

static u8 memmap[96 * 1024] __attribute__((aligned(16)));
static u64 mm_size, mm_key, mm_dsz;
u8 *tk_boot_kstack;
static struct bootinfo bi;
static u8 kmain_stack_dummy;

static u64 get_memmap(void) {
    mm_size = sizeof memmap;
    u32 ver;
    return ((u64(EFIAPI *)(u64 *, void *, u64 *, u64 *, u32 *))BS[BS_GETMEMMAP])(&mm_size, memmap, &mm_key, &mm_dsz, &ver);
}

struct md { u32 type, pad; u64 phys, virt, pages, attr; };

void efi_map_runtime(void (*fn)(u64, u64)) {
    for (u64 o = 0; o + mm_dsz <= mm_size; o += mm_dsz) {
        struct md *d = (struct md *)(memmap + o);
        if (d->type == 5 || d->type == 6 || d->type == 11 || d->type == 12) fn(d->phys, d->pages * 4096);
    }
}

static EFI_GUID G_LOADED = {0x5B1B31A1, 0x9562, 0x11d2, {0x8E, 0x3F, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B}};
static EFI_GUID G_SFS = {0x964E5B22, 0x6459, 0x11D2, {0x8E, 0x39, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B}};
static EFI_GUID G_GOP = {0x9042A9DE, 0x23DC, 0x4A38, {0x96, 0xFB, 0x7A, 0xDE, 0xD0, 0x80, 0x51, 0x6A}};

struct EfiTime { u16 year; u8 month, day, hour, min, sec, pad1; u32 nsec; s16 tz; u8 dl, pad2; };

static u64 days_from_civil(s64 y, u32 m, u32 d) {
    y -= m <= 2;
    s64 era = (y >= 0 ? y : y - 399) / 400;
    u64 yoe = (u64)(y - era * 400);
    u64 doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    u64 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (u64)(era * 146097) + doe - 719468;
}

static u64 boot_epoch; /* unix seconds at kernel start */
static u64 boot_tsc;
u64 uptime_ms(void) { return (rdtsc() - boot_tsc) / bi.tsc_per_ms; }
u64 uptime_us(void) {
    u64 t = rdtsc() - boot_tsc;
    return (t / bi.tsc_per_ms) * 1000 + (t % bi.tsc_per_ms) * 1000 / bi.tsc_per_ms;
}
u64 realtime_sec(void) { return boot_epoch + uptime_ms() / 1000; }
u64 realtime_us(void) { return boot_epoch * 1000000 + uptime_us(); }
void set_realtime(u64 sec) { boot_epoch = sec - uptime_ms() / 1000; }

void tk_poweroff(int reboot) {
    if (!reboot) {
        __asm__ volatile("outw %0,%1" ::"a"((u16)0x2000), "Nd"((u16)0x604)); /* QEMU q35 / ACPI */
        __asm__ volatile("outw %0,%1" ::"a"((u16)0x2000), "Nd"((u16)0xB004)); /* QEMU i440fx */
    }
    ((void(EFIAPI *)(u32, u64, u64, void *))RT[8 + 2])(reboot ? 0 : 2, 0, 0, NULL); /* ResetSystem */
    outb(0x64, 0xFE); /* 8042 reset fallback */
    tk_halt();
}

__attribute__((noreturn)) void kmain(struct bootinfo *);

/* call fn(arg) on a new stack */
void tk_call_on_stack(void (*fn)(struct bootinfo *), struct bootinfo *arg, void *stack_top);
__asm__(".text\n.globl tk_call_on_stack\ntk_call_on_stack:\n"
        " movq %r8, %rsp\n"
        " movq %rcx, %r10\n"
        " movq %rdx, %rcx\n"
        " subq $32, %rsp\n"
        " call *%r10\n"
        " hlt\n");

u64 EFIAPI efi_main(EFI_HANDLE image, struct SystemTable *st) {
    ST = st;
    BS = (u64 *)((u8 *)st->bs_hdr + 24);
    RT = (u64 *)((u8 *)st->rt + 24);
    say("TinyKuznixOS UEFI loader\n");

    /* image info */
    u8 *li = NULL;
    ((u64(EFIAPI *)(void *, EFI_GUID *, void **))BS[BS_HANDLEPROTO])(image, &G_LOADED, (void **)&li);
    if (!li) { say("no loaded-image protocol\n"); return 1; }
    bi.image_base = *(u64 *)(li + 64);
    bi.image_size = *(u64 *)(li + 72);
    void *dev = *(void **)(li + 24);
    if (bi.image_base < ULOW_HI && bi.image_base + bi.image_size > ULOW_LO) {
        say("loader image overlaps user window; cannot continue\n");
        return 1;
    }

    /* time + TSC calibration */
    struct EfiTime t = {0};
    ((u64(EFIAPI *)(void *, void *))RT[0])(&t, NULL);
    boot_epoch = days_from_civil(t.year, t.month, t.day) * 86400 + t.hour * 3600 + t.min * 60 + t.sec;
    u64 t0 = rdtsc();
    ((u64(EFIAPI *)(u64))BS[BS_STALL])(50000);
    bi.tsc_per_ms = (rdtsc() - t0) / 50;
    if (!bi.tsc_per_ms) bi.tsc_per_ms = 2000000;

    /* graphics */
    u8 *gop = NULL;
    ((u64(EFIAPI *)(EFI_GUID *, void *, void **))BS[BS_LOCATEPROTO])(&G_GOP, NULL, (void **)&gop);
    if (gop) {
        u8 *mode = *(u8 **)(gop + 24);
        u8 *info = *(u8 **)(mode + 8);
        bi.fb_base = *(u64 *)(mode + 24);
        bi.fb_w = *(u32 *)(info + 4);
        bi.fb_h = *(u32 *)(info + 8);
        bi.fb_bgr = *(u32 *)(info + 12) == 1;
        bi.fb_stride = *(u32 *)(info + 32);
    }

    /* choose pool region: largest conventional region above the user window */
    if (get_memmap()) { say("GetMemoryMap failed\n"); return 1; }
    u64 best = 0, bestsz = 0, total = 0;
    for (u64 o = 0; o + mm_dsz <= mm_size; o += mm_dsz) {
        struct md *d = (struct md *)(memmap + o);
        u64 s = d->phys, e = d->phys + d->pages * 4096;
        if (d->type == 7 || d->type == 1 || d->type == 2 || d->type == 3 || d->type == 4) total += d->pages * 4096;
        if (d->type != 7) continue;
        /* candidate pieces on either side of the user window (identity map must not overlap it) */
        u64 ls = s < 0x100000 ? 0x100000 : s, le = e < ULOW_LO ? e : ULOW_LO;
        if (le > ls && le - ls > bestsz) best = ls, bestsz = le - ls;
        u64 hs = s < ULOW_HI ? ULOW_HI : s;
        if (e > hs && e - hs > bestsz) best = hs, bestsz = e - hs;
    }
    bi.ram_bytes = total;
    if (bestsz < 12 * 1024 * 1024) { say("not enough free memory (need ~12 MiB contiguous)\n"); return 1; }
    if (bestsz > 512ULL * 1024 * 1024) bestsz = 512ULL * 1024 * 1024;
    bestsz &= ~4095ULL;
    u64 pa = best;
    u64 r = ((u64(EFIAPI *)(u32, u32, u64, u64 *))BS[BS_ALLOCPAGES])(2 /*AllocateAddress*/, 2 /*LoaderData*/, bestsz / 4096, &pa);
    if (r) { say("AllocatePages failed\n"); return 1; }
    tk_boot_kstack = (u8 *)best;                 /* first 32 KiB: syscall/exception stack */
    u8 *main_stack = (u8 *)best + 32768;         /* next 64 KiB: kernel main stack */
    u64 off = 32768 + 65536;

    /* read \initrd.tar from the boot volume */
    bi.initrd = (u8 *)(best + off);
    bi.initrd_size = 0;
    u8 *sfs = NULL;
    ((u64(EFIAPI *)(void *, EFI_GUID *, void **))BS[BS_HANDLEPROTO])(dev, &G_SFS, (void **)&sfs);
    if (sfs) {
        u8 *root = NULL, *f = NULL;
        ((u64(EFIAPI *)(void *, void **))*(u64 *)(sfs + 8))(sfs, (void **)&root);
        static CHAR16 name[] = {'\\', 'i', 'n', 'i', 't', 'r', 'd', '.', 't', 'a', 'r', 0};
        if (root && !((u64(EFIAPI *)(void *, void **, CHAR16 *, u64, u64))*(u64 *)(root + 8))(root, (void **)&f, name, 1, 0)) {
            u64 size = (u64)-1;
            ((u64(EFIAPI *)(void *, u64))*(u64 *)(f + 56))(f, size); /* SetPosition(EOF) */
            ((u64(EFIAPI *)(void *, u64 *))*(u64 *)(f + 48))(f, &size);
            ((u64(EFIAPI *)(void *, u64))*(u64 *)(f + 56))(f, 0);
            if (size && size < bestsz - off - 16 * 1024 * 1024) {
                u64 rd = size;
                ((u64(EFIAPI *)(void *, u64 *, void *))*(u64 *)(f + 32))(f, &rd, bi.initrd);
                bi.initrd_size = rd;
            }
            ((u64(EFIAPI *)(void *))*(u64 *)(f + 16))(f);
        }
    }
    off += (bi.initrd_size + 4095) & ~4095ULL;
    bi.pool_base = best + off;
    bi.pool_pages = (bestsz - off) / 4096;

    /* exit boot services (retry once with a fresh map key) */
    for (int i = 0; i < 4; i++) {
        if (get_memmap()) continue;
        if (!((u64(EFIAPI *)(void *, u64))BS[BS_EXITBS])(image, mm_key)) goto exited;
    }
    say("ExitBootServices failed\n");
    return 1;
exited:
    boot_tsc = rdtsc();
    (void)kmain_stack_dummy;
    tk_call_on_stack(kmain, &bi, main_stack + 65536);
    for (;;) __asm__ volatile("hlt");
}
