/* TinyKuznixOS - x86_64 CPU setup: GDT/TSS, IDT, SYSCALL entry, ring-3 entry/exit */
#include "../../tk.h"

u64 tk_kstack_top, tk_user_rsp, tk_kctx_rsp, tk_exit_code;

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
void tk_run_user_asm_marker(void);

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
    /* SYSCALL entry: build struct sysregs {user_rsp,r11,rcx,r9,r8,r10,rdx,rsi,rdi,rax} on kernel stack */
    ".globl tk_syscall_entry\n"
    "tk_syscall_entry:\n"
    " movq %rsp, tk_user_rsp(%rip)\n"
    " movq tk_kstack_top(%rip), %rsp\n"
    " pushq %rax\n pushq %rdi\n pushq %rsi\n pushq %rdx\n pushq %r10\n pushq %r8\n pushq %r9\n"
    " pushq %rcx\n pushq %r11\n"
    " pushq tk_user_rsp(%rip)\n"
    " movq %rsp, %rcx\n"
    " subq $32, %rsp\n"
    " call tk_syscall_c\n"
    " addq $32, %rsp\n"
    " popq tk_user_rsp(%rip)\n"
    " popq %r11\n popq %rcx\n popq %r9\n popq %r8\n popq %r10\n popq %rdx\n popq %rsi\n popq %rdi\n popq %rax\n"
    " movl $2, %r11d\n" /* user runs with IF=0 */
    " movq tk_user_rsp(%rip), %rsp\n"
    " sysretq\n"
    /* tk_run_user(entry=rcx, usp=rdx): enter ring 3; returns when tk_exit_to_kernel runs */
    ".globl tk_run_user\n"
    "tk_run_user:\n"
    " pushq %rbx\n pushq %rbp\n pushq %rdi\n pushq %rsi\n pushq %r12\n pushq %r13\n pushq %r14\n pushq %r15\n"
    " movq %rsp, tk_kctx_rsp(%rip)\n"
    " pushq $0x23\n pushq %rdx\n pushq $2\n pushq $0x2b\n pushq %rcx\n"
    " xorl %edx, %edx\n xorl %eax, %eax\n"
    " iretq\n"
    ".globl tk_exit_to_kernel\n"
    "tk_exit_to_kernel:\n"
    " movq tk_kctx_rsp(%rip), %rsp\n"
    " popq %r15\n popq %r14\n popq %r13\n popq %r12\n popq %rsi\n popq %rdi\n popq %rbp\n popq %rbx\n"
    " movq tk_exit_code(%rip), %rax\n"
    " ret\n");

/* ---------------- C ---------------- */
struct exc_regs {
    u64 r15, r14, r13, r12, r11, r10, r9, r8, rdi, rsi, rbp, rbx, rdx, rcx, rax;
    u64 vec, err, rip, cs, rflags, rsp, ss;
};

static const char *exc_name[32] = {"#DE", "#DB", "NMI", "#BP", "#OF", "#BR", "#UD", "#NM", "#DF", "?", "#TS",
                                   "#NP", "#SS", "#GP", "#PF", "?",   "#MF", "#AC", "#MC", "#XM", "#VE", "?",
                                   "?",   "?",   "?",   "?",  "?",   "?",   "?",   "?",   "?",   "?"};

int vm_map_user(u64 va);

void tk_exc(struct exc_regs *r) {
    u64 cr2 = 0;
    if (r->vec == 14) {
        __asm__ volatile("mov %%cr2,%0" : "=r"(cr2));
        /* demand paging inside the user window (also for kernel accesses on behalf of user) */
        if (cr2 >= USER_LO && cr2 < USER_HI && !(r->err & 1)) {
            if (vm_map_user(cr2) == 0) return;
        }
    }
    if ((r->cs & 3) == 3) {
        klog("\n[fault] %s at rip=%llx addr=%llx err=%llx - process killed\n", exc_name[r->vec], r->rip, cr2, r->err);
        tk_exit_code = 139;
        tk_exit_to_kernel();
    }
    extern volatile int tk_in_syscall;
    extern volatile u64 tk_cur_nr;
    if (tk_in_syscall) {
        klog("\n[kernel fault in syscall %d] %s rip=%llx addr=%llx err=%llx - process killed\n", (int)tk_cur_nr,
             exc_name[r->vec & 31], r->rip, cr2, r->err);
        tk_in_syscall = 0;
        tk_exit_code = 139;
        tk_exit_to_kernel();
    }
    klog("\nKERNEL EXCEPTION %s rip=%llx cr2=%llx err=%llx rsp=%llx\n", exc_name[r->vec & 31], r->rip, cr2, r->err,
         r->rsp);
    panic("unhandled kernel exception");
}

void tk_halt(void) {
    __asm__ volatile("cli");
    for (;;) __asm__ volatile("hlt");
}

void cpu_init(void) {
    /* kernel stack for syscalls/exceptions from ring 3 */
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
                     "movw %%ax, %%ds\n\tmovw %%ax, %%es\n\tmovw %%ax, %%ss\n\t"
                     "movw %%ax, %%fs\n\tmovw %%ax, %%gs\n\t"
                     "movw $0x30, %%ax\n\tltr %%ax\n"
                     ::"m"(g)
                     : "rax", "memory");

    for (int i = 0; i < 32; i++) {
        u64 a = exc_table[i];
        idt[i].lo = a & 0xFFFF;
        idt[i].sel = 0x08;
        idt[i].attr = 0x8E;
        idt[i].mid = (a >> 16) & 0xFFFF;
        idt[i].hi = a >> 32;
    }
    struct gdtr ig = {sizeof(idt) - 1, (u64)idt};
    __asm__ volatile("lidt %0" ::"m"(ig));

    /* SSE for user programs */
    u64 cr0, cr4;
    __asm__ volatile("mov %%cr0,%0" : "=r"(cr0));
    cr0 = (cr0 & ~4ULL) | 2ULL;
    __asm__ volatile("mov %0,%%cr0" ::"r"(cr0));
    __asm__ volatile("mov %%cr4,%0" : "=r"(cr4));
    cr4 |= (1ULL << 9) | (1ULL << 10);
    __asm__ volatile("mov %0,%%cr4" ::"r"(cr4));
    __asm__ volatile("fninit");

    /* SYSCALL/SYSRET */
    wrmsr(0xC0000080, rdmsr(0xC0000080) | 1);
    wrmsr(0xC0000081, (0x18ULL << 48) | (0x08ULL << 32));
    wrmsr(0xC0000082, (u64)tk_syscall_entry);
    wrmsr(0xC0000084, 0x200 | 0x400 | 0x100 | 0x40000);
}
