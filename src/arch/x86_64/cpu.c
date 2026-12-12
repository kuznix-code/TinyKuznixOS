/* TinyKuznixOS - x86_64 CPU setup: GDT/TSS, IDT, SYSCALL entry, context switch, LAPIC timer, exception handling */
#include "../../tk.h"

u64 tk_kstack_top, tk_user_rsp;
volatile int tk_in_syscall;
volatile u64 tk_ticks;
int tk_have_ticks;

struct gdtr {
    u16 lim;
    u64 base;
} __attribute__((packed));
struct idtent {
    u16 lo, sel;
    u8 ist, attr;
    u16 mid;
    u32 hi, zero;
} __attribute__((packed));
struct tss {
    u32 r0;
    u64 rsp0, rsp1, rsp2, r1, ist[7], r2;
    u16 r3, iopb;
} __attribute__((packed));

static u64 gdt[8] __attribute__((aligned(16)));
static struct tss tss;
static struct idtent idt[256] __attribute__((aligned(16)));

extern u64 exc_table[32];
void tk_syscall_entry(void);
void irq_timer_stub(void);
void irq_default_stub(void);

/* ---------------- assembly ---------------- */
__asm__(
    ".text\n"
    ".macro EXC n, err\n"
    "exc\\n:\n"
    ".if \\err == 0\n pushq $0\n.endif\n"
    " pushq $\\n\n"
    " jmp exc_common\n"
    ".endm\n"
    "EXC 0,0\nEXC 1,0\nEXC 2,0\nEXC 3,0\nEXC 4,0\nEXC 5,0\nEXC 6,0\nEXC 7,0\n"
    "EXC 8,1\nEXC 9,0\nEXC 10,1\nEXC 11,1\nEXC 12,1\nEXC 13,1\nEXC 14,1\nEXC 15,0\n"
    "EXC 16,0\nEXC 17,1\nEXC 18,0\nEXC 19,0\nEXC 20,0\nEXC 21,1\nEXC 22,0\nEXC 23,0\n"
    "EXC 24,0\nEXC 25,0\nEXC 26,0\nEXC 27,0\nEXC 28,0\nEXC 29,1\nEXC 30,1\nEXC 31,0\n"
    ".globl irq_timer_stub\n"
    "irq_timer_stub:\n pushq $0\n pushq $0x40\n jmp exc_common\n"
    ".globl irq_default_stub\n"
    "irq_default_stub:\n pushq $0\n pushq $0xFFFF\n jmp exc_common\n"
    "exc_common:\n"
    " pushq %rax\n pushq %rcx\n pushq %rdx\n pushq %rbx\n pushq %rbp\n pushq %rsi\n pushq %rdi\n"
    " pushq %r8\n pushq %r9\n pushq %r10\n pushq %r11\n pushq %r12\n pushq %r13\n pushq %r14\n pushq %r15\n"
    " cld\n"
    " movq %rsp, %rcx\n"
    " subq $32, %rsp\n"
    " call tk_exc\n"
    " addq $32, %rsp\n"
    " popq %r15\n popq %r14\n popq %r13\n popq %r12\n popq %r11\n popq %r10\n popq %r9\n popq %r8\n"
    " popq %rdi\n popq %rsi\n popq %rbp\n popq %rbx\n popq %rdx\n popq %rcx\n popq %rax\n"
    " addq $16, %rsp\n"
    " iretq\n"
    ".data\n"
    ".balign 8\n"
    ".globl exc_table\n"
    "exc_table:\n"
    ".irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31\n"
    " .quad exc\\n\n"
    ".endr\n"
    ".text\n"
    /* SYSCALL entry: build struct regs (every GPR) on the current task's kernel stack */
    ".globl tk_syscall_entry\n"
    "tk_syscall_entry:\n"
    " movq %rsp, tk_user_rsp(%rip)\n"
    " movq tk_kstack_top(%rip), %rsp\n"
    " pushq tk_user_rsp(%rip)\n"
    " pushq %r11\n pushq %rcx\n pushq %rax\n pushq %rdi\n pushq %rsi\n pushq %rdx\n pushq %r10\n pushq %r8\n pushq %r9\n"
    " pushq %rbp\n pushq %rbx\n pushq %r12\n pushq %r13\n pushq %r14\n pushq %r15\n"
    " cld\n"
    " movq %rsp, %rcx\n"
    " subq $32, %rsp\n"
    " call tk_syscall_c\n"
    " addq $32, %rsp\n"
    ".globl tk_ret_user_entry\n"
    "tk_ret_user_entry:\n" /* rsp -> struct regs */
    " popq %r15\n popq %r14\n popq %r13\n popq %r12\n popq %rbx\n popq %rbp\n popq %r9\n popq %r8\n popq %r10\n"
    " popq %rdx\n popq %rsi\n popq %rdi\n popq %rax\n popq %rcx\n popq %r11\n"
    " popq %rsp\n"
    " sysretq\n"
    /* tk_ret_user(regs): return to user mode from an arbitrary kernel context */
    ".globl tk_ret_user\n"
    "tk_ret_user:\n"
    " movq %rcx, %rsp\n"
    " jmp tk_ret_user_entry\n"
    /* tk_iret_asm(struct exc_regs *src): rebuild the 22-qword frame at the top of the task's kernel stack, iretq */
    ".globl tk_iret_asm\n"
    "tk_iret_asm:\n"
    " movq %rcx, %rsi\n"
    " movq tk_kstack_top(%rip), %rsp\n"
    " subq $176, %rsp\n"
    " movq %rsp, %rdi\n"
    " movl $22, %ecx\n"
    " cld\n"
    " rep movsq\n"
    " popq %r15\n popq %r14\n popq %r13\n popq %r12\n popq %r11\n popq %r10\n popq %r9\n popq %r8\n"
    " popq %rdi\n popq %rsi\n popq %rbp\n popq %rbx\n popq %rdx\n popq %rcx\n popq %rax\n"
    " addq $16, %rsp\n"
    " iretq\n"
    /* tk_ctx_switch(u64 *old_ksp, u64 new_ksp): MS ABI callee-saved registers */
    ".globl tk_ctx_switch\n"
    "tk_ctx_switch:\n"
    " pushq %rbp\n pushq %rbx\n pushq %rdi\n pushq %rsi\n pushq %r12\n pushq %r13\n pushq %r14\n pushq %r15\n"
    " movq %rsp, (%rcx)\n"
    " movq %rdx, %rsp\n"
    " popq %r15\n popq %r14\n popq %r13\n popq %r12\n popq %rsi\n popq %rdi\n popq %rbx\n popq %rbp\n"
    " ret\n");

void tk_iret_asm(struct exc_regs *src);
void tk_iret_user(struct exc_regs *r) {
    static struct exc_regs buf; /* single CPU, IF=0 in the kernel: a static copy avoids overlap with the live stack */
    memcpy(&buf, r, sizeof buf);
    tk_iret_asm(&buf);
}
/* FPU/SSE/AVX state.  With XSAVE (CPUID.1:ECX[26]) the kernel turns on CR4.OSXSAVE and XCR0 so AVX code works (libc builds
 * for x86-64-v3 contain it and fault with #UD otherwise); tasks then save/restore the whole XSAVE area. */
static int tk_xsave;
static u32 tk_xmask;
void fxs_save(void *a) { __asm__ volatile("fxsave (%0)" ::"r"(a) : "memory"); }
void fxs_restore(const void *a) { __asm__ volatile("fxrstor (%0)" ::"r"(a) : "memory"); }
void fx_save(void *a) {
    if (tk_xsave) __asm__ volatile("xsave (%0)" ::"r"(a), "a"(tk_xmask), "d"(0u) : "memory");
    else fxs_save(a);
}
void fx_restore(const void *a) {
    if (tk_xsave) __asm__ volatile("xrstor (%0)" ::"r"(a), "a"(tk_xmask), "d"(0u) : "memory");
    else fxs_restore(a);
}
void fx_init(void *a) {
    memset(a, 0, TK_FXSZ);
    *(u16 *)a = 0x037F;
    *(u32 *)((u8 *)a + 24) = 0x1F80;
}
void tss_set_rsp0(u64 top) { tss.rsp0 = top; }

/* ---------------- LAPIC ---------------- */
static volatile u32 *lapic;
static int x2apic, lapic_on;
static void lapic_write(int reg, u32 v) {
    if (x2apic) wrmsr(0x800 + (reg >> 4), v);
    else lapic[reg >> 2] = v;
}
static u32 lapic_read(int reg) { return x2apic ? (u32)rdmsr(0x800 + (reg >> 4)) : lapic[reg >> 2]; }
static void lapic_eoi(void) {
    if (lapic_on) lapic_write(0xB0, 0);
}
static void cpuid(u32 leaf, u32 *a, u32 *b, u32 *c, u32 *d) {
    __asm__ volatile("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d) : "a"(leaf), "c"(0));
}

int timer_init(u64 tsc_per_ms) {
    u32 a, b, c, d;
    cpuid(1, &a, &b, &c, &d);
    if (!(d & (1u << 9))) return 0; /* no local APIC */
    outb(0x21, 0xFF); outb(0xA1, 0xFF); /* mask the legacy PIC: we only use the LAPIC timer */
    u64 base = rdmsr(0x1B);
    if (!(base & (1ULL << 11))) wrmsr(0x1B, base | (1ULL << 11));
    base = rdmsr(0x1B);
    x2apic = (int)((base >> 10) & 1);
    u64 phys = base & 0xFFFFF000ULL;
    if (!x2apic) {
        if (phys >= 0x100000000ULL) {
            extern void vm_map_mmio(u64, u64);
            vm_map_mmio(phys, 4096);
        }
        lapic = (volatile u32 *)phys;
    }
    lapic_on = 1;
    lapic_write(0xF0, 0x1FF); /* enable, spurious vector 0xFF */
    lapic_write(0x80, 0);     /* task priority: accept everything */
    lapic_write(0x320, 0x10000 | 0x40); /* timer masked */
    lapic_write(0x3E0, 3);              /* divide by 16 */
    lapic_write(0x380, 0xFFFFFFFFu);
    u64 t0 = rdtsc(), span = tsc_per_ms * 10;
    while (rdtsc() - t0 < span) cpu_relax();
    u32 left = lapic_read(0x390);
    lapic_write(0x380, 0);
    u64 per10 = 0xFFFFFFFFu - left;
    if (per10 < 1000) { lapic_on = 0; return 0; }
    u64 cnt = per10 * (1000 / HZ) / 10;
    if (cnt < 100) cnt = 100;
    lapic_write(0x320, 0x40 | (1 << 17)); /* periodic, vector 0x40 */
    lapic_write(0x3E0, 3);
    lapic_write(0x380, (u32)cnt);
    tk_have_ticks = 1;
    return 1;
}

/* ---------------- exceptions ---------------- */
static const char *exc_name[32] = {"#DE", "#DB", "NMI", "#BP", "#OF", "#BR", "#UD", "#NM", "#DF", "?", "#TS",
                                   "#NP", "#SS", "#GP", "#PF", "?",   "#MF", "#AC", "#MC", "#XM", "#VE", "?",
                                   "?",   "?",   "?",   "?",  "?",   "?",   "?",   "?",   "?",   "?"};

static int exc_signal(u64 vec) {
    switch (vec) {
    case 0: case 16: case 19: return SIGFPE;
    case 1: case 3: return SIGTRAP;
    case 4: case 5: return SIGSEGV;
    case 6: case 7: return SIGILL;
    case 17: case 11: case 12: return SIGBUS;
    default: return SIGSEGV;
    }
}

static void dump_regs(struct exc_regs *r, u64 cr2) {
    klog("rip=%llx cs=%llx rflags=%llx rsp=%llx err=%llx cr2=%llx\n", r->rip, r->cs, r->rflags, r->rsp, r->err, cr2);
    klog("rax=%llx rbx=%llx rcx=%llx rdx=%llx rsi=%llx rdi=%llx rbp=%llx\n", r->rax, r->rbx, r->rcx, r->rdx, r->rsi,
         r->rdi, r->rbp);
    if ((r->cs & 3) == 0) {
        klog("stack:");
        u64 *sp = (u64 *)r->rsp;
        for (int i = 0; i < 8; i++) klog(" %llx", sp[i]);
        klog("\n");
    }
}

void tk_exc(struct exc_regs *r) {
    if ((r->cs & 3) == 3) { r->cs |= 3; r->ss |= 3; } /* never IRETQ to ring 3 with an RPL-0 SS (fixes #GP loop in init) */
    if (r->vec == 0x40) {
        lapic_eoi();
        tk_ticks++;
        sched_tick(r);
        return;
    }
    if (r->vec >= 32) { /* spurious or unexpected vector */
        lapic_eoi();
        return;
    }
    u64 cr2 = 0;
    int user = (r->cs & 3) == 3;
    if (r->vec == 14) {
        __asm__ volatile("mov %%cr2,%0" : "=r"(cr2));
        if (current && current->mm && ((cr2 >= ULOW_LO && cr2 < ULOW_HI) || (cr2 >= UHI_LO && cr2 < UHI_HI))) {
            int rc = mm_fault(current->mm, cr2, (u32)r->err);
            if (rc == 0) return;
            if (rc == -2) {
                klog("\n[pid %d %s] out of memory while paging in %llx - killed\n", current->tid, current->comm, cr2);
                if (user) { sig_from_exc(r, SIGKILL); return; }
                do_exit_group(137);
            }
        }
    }
    if (user) {
        klog("\n[pid %d %s] %s at rip=%llx addr=%llx err=%llx\n", current->tid, current->comm, exc_name[r->vec], r->rip,
             cr2, r->err);
        dump_regs(r, cr2);
        klog("fsbase=%llx ss=%llx code:", rdmsr(0xC0000100), r->ss);
        { u8 ib[12]; if (!copy_from_user(ib, r->rip, sizeof ib)) for (int i = 0; i < 12; i++) klog(" %x", ib[i]); }
        klog("\n");
        sig_from_exc(r, exc_signal(r->vec));
        return;
    }
    /* fault in kernel mode */
    if (current && current->tid > 0 && !(current->flags & TF_EXITING)) {
        klog("\n[kernel fault in pid %d %s, syscall %d] %s\n", current->tid, current->comm, current->sys_nr,
             exc_name[r->vec & 31]);
        dump_regs(r, cr2);
        do_exit_group(139);
    }
    klog("\nKERNEL EXCEPTION %s\n", exc_name[r->vec & 31]);
    dump_regs(r, cr2);
    panic("unhandled kernel exception");
}

void tk_halt(void) {
    __asm__ volatile("cli");
    for (;;) __asm__ volatile("hlt");
}

static void idt_set(int v, u64 a) {
    idt[v].lo = a & 0xFFFF;
    idt[v].sel = 0x08;
    idt[v].attr = 0x8E;
    idt[v].mid = (a >> 16) & 0xFFFF;
    idt[v].hi = a >> 32;
    idt[v].ist = 0;
    idt[v].zero = 0;
}

void cpu_init(void) {
    extern u8 *tk_boot_kstack; /* contiguous 32 KiB block reserved by efi.c */
    tk_kstack_top = (u64)tk_boot_kstack + 32768;

    gdt[0] = 0;
    gdt[1] = 0x00AF9A000000FFFFULL; /* 0x08 kernel code */
    gdt[2] = 0x00CF92000000FFFFULL; /* 0x10 kernel data */
    gdt[3] = 0x00CFFA000000FFFFULL; /* 0x18 user code32 (unused, for SYSRET layout) */
    gdt[4] = 0x00CFF2000000FFFFULL; /* 0x20 user data */
    gdt[5] = 0x00AFFA000000FFFFULL; /* 0x28 user code64 */
    tss.rsp0 = tk_kstack_top;
    tss.iopb = sizeof(tss);
    u64 tb = (u64)&tss, tl = sizeof(tss) - 1;
    gdt[6] = (tl & 0xFFFF) | ((tb & 0xFFFFFF) << 16) | (0x89ULL << 40) | (((tl >> 16) & 0xF) << 48) |
             (((tb >> 24) & 0xFF) << 56);
    gdt[7] = tb >> 32;
    struct gdtr g = {sizeof(gdt) - 1, (u64)gdt};
    __asm__ volatile("lgdt %0\n\t"
                     "pushq $0x08\n\t"
                     "leaq 1f(%%rip), %%rax\n\t"
                     "pushq %%rax\n\t"
                     "lretq\n"
                     "1:\n\t"
                     "movw $0x10, %%ax\n\t"
                     "movw %%ax, %%ss\n\t"
                     /* DS/ES/FS/GS stay null (like Linux): a DPL-0 selector left in them makes IRETQ/SYSRET to ring 3
                      * reload them, and CPUs differ in whether that also clobbers the FS base used for TLS */
                     "xorl %%eax, %%eax\n\t"
                     "movw %%ax, %%ds\n\tmovw %%ax, %%es\n\t"
                     "movw %%ax, %%fs\n\tmovw %%ax, %%gs\n\t"
                     "movw $0x30, %%ax\n\tltr %%ax\n"
                     ::"m"(g)
                     : "rax", "memory");

    for (int i = 0; i < 256; i++) idt_set(i, (u64)irq_default_stub);
    for (int i = 0; i < 32; i++) idt_set(i, exc_table[i]);
    idt_set(0x40, (u64)irq_timer_stub);
    struct gdtr ig = {sizeof(idt) - 1, (u64)idt};
    __asm__ volatile("lidt %0" ::"m"(ig));

    /* SSE/FXSR for user programs (the kernel itself is built without SSE) */
    u64 cr0, cr4;
    __asm__ volatile("mov %%cr0,%0" : "=r"(cr0));
    cr0 = (cr0 & ~4ULL) | 2ULL;
    __asm__ volatile("mov %0,%%cr0" ::"r"(cr0));
    __asm__ volatile("mov %%cr4,%0" : "=r"(cr4));
    cr4 |= (1ULL << 9) | (1ULL << 10);
    __asm__ volatile("mov %0,%%cr4" ::"r"(cr4));
    {
        u32 a, b, c, d;
        cpuid(1, &a, &b, &c, &d);
        if (c & (1u << 26)) { /* XSAVE */
            cpuid(0xD, &a, &b, &c, &d);
            u32 m = a & 7; /* x87, SSE, AVX */
            if ((m & 3) == 3) {
                for (int tries = 0; tries < 2; tries++) {
                    __asm__ volatile("mov %%cr4,%0" : "=r"(cr4));
                    cr4 |= 1ULL << 18; /* OSXSAVE */
                    __asm__ volatile("mov %0,%%cr4" ::"r"(cr4));
                    __asm__ volatile(".byte 0x0f,0x01,0xd1" ::"c"(0), "a"(m), "d"(0) : "memory"); /* xsetbv */
                    cpuid(0xD, &a, &b, &c, &d);
                    if (b <= TK_FXSZ) break;
                    m &= 3; /* area too big for the task struct: SSE only */
                }
                tk_xmask = m;
                tk_xsave = 1;
            }
        }
    }
    __asm__ volatile("fninit");

    /* SYSCALL/SYSRET: kernel runs with IF=0 (SFMASK clears IF, DF, TF, AC) */
    wrmsr(0xC0000080, rdmsr(0xC0000080) | 1);
    /* STAR[63:48] carries RPL 3 (0x1B): SYSRET gives SS=0x23, CS=0x2B. Some CPUs do not force the RPL bits, and an SS of
     * 0x20 in user mode makes the IRETQ after the first timer interrupt fault with #GP(0x20). */
    wrmsr(0xC0000081, (0x1BULL << 48) | (0x08ULL << 32));
    wrmsr(0xC0000082, (u64)tk_syscall_entry);
    wrmsr(0xC0000084, 0x200 | 0x400 | 0x100 | 0x40000);
}
