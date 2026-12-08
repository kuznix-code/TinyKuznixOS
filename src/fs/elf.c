/* TinyKuznixOS - ELF64 loader (static, PIE, and dynamic via PT_INTERP) */
#include "../tk.h"

u64 u_brk_start, u_brk_cur, u_mmap_next;

struct ehdr {
    u8 ident[16];
    u16 type, machine;
    u32 version;
    u64 entry, phoff, shoff;
    u32 flags;
    u16 ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} __attribute__((packed));
struct phdr {
    u32 type, flags;
    u64 off, vaddr, paddr, filesz, memsz, align;
} __attribute__((packed));

#define PT_LOAD 1
#define PT_INTERP 3

struct loaded {
    u64 entry, phdr_addr, phnum, end, base;
    char interp[128];
    int has_interp;
};

static int load_image(const u8 *d, u64 n, u64 base_for_dyn, u64 limit, struct loaded *L, int commit) {
    const struct ehdr *e = (const struct ehdr *)d;
    if (n < sizeof *e || e->ident[0] != 0x7f || e->ident[1] != 'E' || e->ident[2] != 'L' || e->ident[3] != 'F') return -8;
    if (e->ident[4] != 2 || e->machine != 62 || (e->type != 2 && e->type != 3)) return -8;
    u64 base = e->type == 3 ? base_for_dyn : 0;
    L->base = base;
    L->entry = base + e->entry;
    L->phnum = e->phnum;
    L->end = 0;
    L->has_interp = 0;
    L->phdr_addr = 0;
    for (int i = 0; i < e->phnum; i++) {
        const struct phdr *p = (const struct phdr *)(d + e->phoff + (u64)i * e->phentsize);
        if (p->type == PT_INTERP && p->filesz < sizeof L->interp) {
            memcpy(L->interp, d + p->off, p->filesz);
            L->interp[p->filesz] = 0;
            L->has_interp = 1;
        }
        if (p->type != PT_LOAD) continue;
        u64 va = base + p->vaddr;
        if (p->memsz > limit || va < USER_LO || va > limit || va + p->memsz > limit || p->filesz > p->memsz ||
            p->off > n || p->filesz > n || p->off + p->filesz > n)
            return -8;
        if (commit) {
            for (u64 a = va & ~4095ULL; a < va + p->memsz; a += 4096)
                if (vm_map_user(a)) return -12;
            memcpy((void *)va, d + p->off, p->filesz);
        }
        if (p->off == 0) L->phdr_addr = va + e->phoff;
        if (va + p->memsz > L->end) L->end = va + p->memsz;
    }
    if (!L->phdr_addr) L->phdr_addr = base + e->phoff; /* best effort */
    return 0;
}

static u64 rnd = 0x9E3779B97F4A7C15ULL;
u64 tk_rand(void) {
    rnd ^= rdtsc();
    rnd ^= rnd << 13; rnd ^= rnd >> 7; rnd ^= rnd << 17;
    return rnd;
}

int elf_exec(const char *path, int argc, const char *const *argv, const char *const *envp, u64 *entry, u64 *sp_out) {
    const u8 *d; u64 n; int isdir;
    if (tar_lookup(path, &d, &n, &isdir) || isdir) return -2;
    /* validate header before wiping the old image */
    if (n < 64 || d[0] != 0x7f || d[1] != 'E') return -8;

    /* phase 1: validate everything while the caller's memory is still intact */
    struct loaded L, I;
    const u8 *id = NULL; u64 in = 0; int idir;
    int r = load_image(d, n, 0x400000, USER_BRK_LIMIT, &L, 0);
    if (r) return r;
    if (L.has_interp) {
        if (tar_lookup(L.interp, &id, &in, &idir) || idir) return -2;
        r = load_image(id, in, USER_INTERP_BASE, USER_MMAP_LO, &I, 0);
        if (r) return r;
    }
    /* phase 2: commit */
    vm_unmap_all_user();
    r = load_image(d, n, 0x400000, USER_BRK_LIMIT, &L, 1);
    if (r) return r;
    u64 start = L.entry, interp_base = 0;
    if (L.has_interp) {
        r = load_image(id, in, USER_INTERP_BASE, USER_MMAP_LO, &I, 1);
        if (r) return r;
        start = I.entry;
        interp_base = I.base;
    }
    u_brk_start = u_brk_cur = (L.end + 4095) & ~4095ULL;
    u_mmap_next = USER_MMAP_LO;

    /* ---- build initial stack ---- */
    u64 sp = USER_STACK_TOP;
    u64 uargv[64], uenvp[32];
    int envc = 0;
    if (argc > 63) argc = 63;
    static const char *defenv[] = {"PATH=/bin:/sbin:/usr/bin:/usr/sbin", "HOME=/", "TERM=linux", "USER=root", NULL};
    const char *const *env = envp ? envp : defenv;
    for (int i = 0; env[i] && envc < 31; i++) {
        u64 l = strlen(env[i]) + 1;
        sp -= l;
        memcpy((void *)sp, env[i], l);
        uenvp[envc++] = sp;
    }
    for (int i = argc - 1; i >= 0; i--) {
        u64 l = strlen(argv[i]) + 1;
        sp -= l;
        memcpy((void *)sp, argv[i], l);
        uargv[i] = sp;
    }
    sp &= ~15ULL;
    sp -= 16;
    u64 randp = sp;
    ((u64 *)randp)[0] = tk_rand();
    ((u64 *)randp)[1] = tk_rand();
    u64 aux[][2] = {{3, L.phdr_addr}, {4, 56}, {5, L.phnum}, {6, 4096}, {7, interp_base}, {8, 0}, {9, L.entry},
                    {11, 0}, {12, 0}, {13, 0}, {14, 0}, {23, 0}, {25, randp}, {0, 0}};
    int naux = sizeof aux / sizeof aux[0];
    u64 words = 1 + (argc + 1) + (envc + 1) + naux * 2;
    sp -= words * 8;
    sp &= ~15ULL;
    u64 *p = (u64 *)sp;
    *p++ = argc;
    for (int i = 0; i < argc; i++) *p++ = uargv[i];
    *p++ = 0;
    for (int i = 0; i < envc; i++) *p++ = uenvp[i];
    *p++ = 0;
    for (int i = 0; i < naux; i++) { *p++ = aux[i][0]; *p++ = aux[i][1]; }
    *entry = start;
    *sp_out = sp;
    return 0;
}
