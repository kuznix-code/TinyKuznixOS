/* TinyKuznixOS - boot code shared by the UEFI and the legacy BIOS entry points: boot info block, wall clock + uptime,
 * switching to the kernel's own stack. */
#include "../../tk.h"

struct bootinfo tk_bi;
u8 *tk_boot_kstack; /* 32 KiB block reserved by the loader: syscall/exception stack of the boot task */

static u64 boot_epoch; /* unix seconds at kernel start */
static u64 boot_tsc;

u64 tk_days_from_civil(s64 y, u32 m, u32 d) {
    y -= m <= 2;
    s64 era = (y >= 0 ? y : y - 399) / 400;
    u64 yoe = (u64)(y - era * 400);
    u64 doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    u64 doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (u64)(era * 146097) + doe - 719468;
}

void tk_time_init(u64 epoch, u64 tsc) {
    boot_epoch = epoch;
    boot_tsc = tsc;
}
void tk_time_set_epoch(u64 epoch) { boot_epoch = epoch; }

u64 uptime_ms(void) { return (rdtsc() - boot_tsc) / tk_bi.tsc_per_ms; }
u64 uptime_us(void) {
    u64 t = rdtsc() - boot_tsc;
    return (t / tk_bi.tsc_per_ms) * 1000 + (t % tk_bi.tsc_per_ms) * 1000 / tk_bi.tsc_per_ms;
}
u64 realtime_sec(void) { return boot_epoch + uptime_ms() / 1000; }
u64 realtime_us(void) { return boot_epoch * 1000000 + uptime_us(); }
void set_realtime(u64 sec) { boot_epoch = sec - uptime_ms() / 1000; }

/* Add the free range [s, e) to the boot info's extra-region list: clipped to stay above 1 MiB and out of the user window
 * (0x200000-0x2000000, whose physical RAM the kernel never uses), page aligned, merged with the previous range. */
static void add_one(u64 s, u64 e) {
    s = (s + 4095) & ~4095ULL;
    e &= ~4095ULL;
    if (e <= s) return;
    struct bootinfo *b = &tk_bi;
    if (b->nreg && b->reg[b->nreg - 1].base + b->reg[b->nreg - 1].pages * 4096 == s) {
        b->reg[b->nreg - 1].pages += (e - s) / 4096;
        return;
    }
    if (b->nreg >= BI_MAXREG) return;
    b->reg[b->nreg].base = s;
    b->reg[b->nreg].pages = (e - s) / 4096;
    b->nreg++;
}
void tk_add_free_range(u64 s, u64 e) {
    if (s < 0x100000) s = 0x100000;
    if (e <= s) return;
    if (s < ULOW_LO) { add_one(s, e < ULOW_LO ? e : ULOW_LO); }
    if (e > ULOW_HI) add_one(s > ULOW_HI ? s : ULOW_HI, e);
}

/* call fn(arg) on a new stack (MS x64 ABI: rcx = fn, rdx = arg, r8 = stack top) */
void tk_call_on_stack(void (*fn)(struct bootinfo *), struct bootinfo *arg, void *stack_top);
__asm__(".text\n.globl tk_call_on_stack\ntk_call_on_stack:\n"
        " movq %r8, %rsp\n"
        " movq %rcx, %r10\n"
        " movq %rdx, %rcx\n"
        " subq $32, %rsp\n"
        " call *%r10\n"
        " hlt\n");
