/* TinyKuznixOS - ELF64 loader: static, PIE and dynamic (PT_INTERP, e.g. musl's ld.so), #! scripts */
#include "../tk.h"
#include "../core/abi.h"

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
#define PT_PHDR 6
#define PT_GNU_STACK 0x6474e551

static u64 rnd = 0x9E3779B97F4A7C15ULL;
u64 tk_rand(void) {
    rnd ^= rdtsc();
    rnd ^= rnd << 13; rnd ^= rnd >> 7; rnd ^= rnd << 17;
    return rnd * 0x2545F4914F6CDD1DULL;
}

struct loaded {
    u64 entry, phdr_addr, phnum, phent, end, base;
    char interp[160];
    int has_interp;
};

struct inode *tk_find_exec(const char *path, int *err) {
    struct inode *i;
    struct inode *cwd = (current && current->fs) ? current->fs->cwd : vfs_root();
    int r = vfs_lookup(cwd, path, 1, &i);
    if (r) { *err = r; return NULL; }
    if ((i->mode & S_IFMT) == S_IFDIR) { iput(i); *err = -EACCES; return NULL; }
    if ((i->mode & S_IFMT) != S_IFREG) { iput(i); *err = -EACCES; return NULL; }
    if (!(i->mode & 0111)) { iput(i); *err = -EACCES; return NULL; }
    return i;
}

static int read_hdrs(struct inode *ino, struct ehdr *e, u8 *ph, u64 phmax) {
    if (ino_read(ino, 0, e, sizeof *e) < (int)sizeof *e) return -ENOEXEC;
    if (e->ident[0] != 0x7f || e->ident[1] != 'E' || e->ident[2] != 'L' || e->ident[3] != 'F') return -ENOEXEC;
    if (e->ident[4] != 2 || e->ident[5] != 1 || e->machine != 62 || (e->type != 2 && e->type != 3)) return -ENOEXEC;
    if (e->phentsize != sizeof(struct phdr) || e->phnum == 0 || (u64)e->phnum * e->phentsize > phmax) return -ENOEXEC;
    if (ino_read(ino, e->phoff, ph, (u64)e->phnum * e->phentsize) < (int)((u64)e->phnum * e->phentsize)) return -ENOEXEC;
    return 0;
}

static int map_image(struct mm *mm, struct inode *ino, struct ehdr *e, u8 *phs, u64 pie_base, struct loaded *L) {
    u64 base = e->type == 3 ? pie_base : 0;
    L->base = base;
    L->entry = base + e->entry;
    L->phnum = e->phnum;
    L->phent = e->phentsize;
    L->end = 0;
    L->has_interp = 0;
    L->phdr_addr = 0;
    u64 first_load_va = 0;
    int have_first = 0;
    for (int i = 0; i < e->phnum; i++) {
        struct phdr *p = (struct phdr *)(phs + (u64)i * e->phentsize);
        if (p->type == PT_INTERP) {
            if (p->filesz == 0 || p->filesz >= sizeof L->interp) return -ENOEXEC;
            if (ino_read(ino, p->off, L->interp, p->filesz) < (int)p->filesz) return -ENOEXEC;
            L->interp[p->filesz] = 0;
            L->has_interp = 1;
        } else if (p->type == PT_PHDR) {
            L->phdr_addr = base + p->vaddr;
        }
        if (p->type != PT_LOAD || p->memsz == 0) continue;
        if (p->filesz > p->memsz || p->off + p->filesz > ino->size || p->off + p->filesz < p->off) return -ENOEXEC;
        u64 va = base + p->vaddr;
        u64 lo = va & ~(PAGE - 1), hi = (va + p->memsz + PAGE - 1) & ~(PAGE - 1);
        int low = lo >= ULOW_LO && hi <= ULOW_HI, high = lo >= UHI_LO && hi <= UMMAP_LO;
        if (!low && !high) return -ENOEXEC;
        u32 prot = ((p->flags & 4) ? PROT_READ : 0) | ((p->flags & 2) ? PROT_WRITE : 0) | ((p->flags & 1) ? PROT_EXEC : 0);
        if (!prot) prot = PROT_READ;
        u64 foff = p->off & ~(PAGE - 1), fsz = p->filesz + (p->off & (PAGE - 1));
        int r = mm_map(mm, lo, hi - lo, prot, MAP_FIXED | MAP_PRIVATE, ino, foff, fsz, NULL);
        if (r) return r;
        if (!have_first && p->off == 0) { first_load_va = va; have_first = 1; }
        if (va + p->memsz > L->end) L->end = va + p->memsz;
    }
    if (!L->end) return -ENOEXEC;
    if (!L->phdr_addr) L->phdr_addr = (have_first ? first_load_va : base) + e->phoff;
    return 0;
}

int tk_put_user(struct mm *mm, u64 va, const void *src, u64 n) {
    const u8 *s = src;
    while (n) {
        u8 *k = mm_kptr(mm, va, 1);
        if (!k) return -EFAULT;
        u64 c = PAGE - (va & (PAGE - 1));
        if (c > n) c = n;
        memcpy(k, s, c);
        va += c; s += c; n -= c;
    }
    return 0;
}

int tk_get_user(struct mm *mm, u64 va, void *dst, u64 n) {
    u8 *d = dst;
    while (n) {
        u8 *k = mm_kptr(mm, va, 0);
        if (!k) return -EFAULT;
        u64 c = PAGE - (va & (PAGE - 1));
        if (c > n) c = n;
        memcpy(d, k, c);
        va += c; d += c; n -= c;
    }
    return 0;
}

/* Which syscall ABI does this ELF speak?  EI_OSABI first, then the vendor of its PT_NOTEs, then the tkabi hint. */
static int elf_abi(struct inode *ino, struct ehdr *e, u8 *phs) {
    int a = ABI_LINUX;
    switch (e->ident[7]) {
    case 9: a = ABI_FREEBSD; break;
    case 12: a = ABI_OPENBSD; break;
    case 2: a = ABI_NETBSD; break;
    }
    for (int i = 0; i < e->phnum && a == ABI_LINUX; i++) {
        struct phdr *p = (struct phdr *)(phs + (u64)i * e->phentsize);
        if (p->type != 4 /* PT_NOTE */ || p->filesz < 12 || p->filesz > 512) continue;
        u8 nb[512];
        if (ino_read(ino, p->off, nb, p->filesz) < (int)p->filesz) continue;
        for (u64 o = 0; o + 12 <= p->filesz;) {
            u32 nsz = *(u32 *)(nb + o), dsz = *(u32 *)(nb + o + 4);
            const char *name = (const char *)nb + o + 12;
            if (nsz && o + 12 + nsz <= p->filesz) {
                if (!strncmp(name, "FreeBSD", 8)) a = ABI_FREEBSD;
                else if (!strncmp(name, "OpenBSD", 8)) a = ABI_OPENBSD;
                else if (!strncmp(name, "NetBSD", 7)) a = ABI_NETBSD;
                else if (!strncmp(name, "Fuchsia", 8) || !strncmp(name, "Zircon", 7)) a = ABI_ZIRCON;
            }
            o += 12 + ((nsz + 3) & ~3u) + ((dsz + 3) & ~3u);
        }
    }
    if (a == ABI_LINUX && current && current->abi_hint) a = current->abi_hint;
    return a;
}

#define MAXARG 512
/* Map the user stack and lay out argc/argv/envp/auxv (System V x86-64 layout, shared by every ABI that loads through here) */
int tk_build_stack(struct mm *mm, const char *path, int argc, char **argv, int envc, char **envp, const struct stack_in *si, u64 *sp_out) {
    int r;
    u64 sbase = USTACK_TOP - USTACK_SIZE;
    r = mm_map(mm, sbase, USTACK_SIZE + PAGE, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE | MAP_ANON | VM_STACK, NULL, 0, 0, NULL);
    if (r) return r;
    u64 sp = USTACK_TOP + PAGE; /* top of the mapped stack area (one guard-free page above USTACK_TOP) */
    static const char *defenv[] = {"PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", "HOME=/root",
                                   "TERM=linux", "USER=root", "SHELL=/bin/sh", NULL};
    /* uargv / uenvp / buf are ~17 KiB: they live on the heap (a script exec runs elf_load twice and the kernel stack is 32 KiB) */
    u64 *uargv = kmalloc(sizeof(u64) * (2 * MAXARG + MAXARG * 2 + 64));
    if (!uargv) return -ENOMEM;
    u64 *uenvp = uargv + MAXARG;
    u64 *buf = uenvp + MAXARG;
    int use_def = envp == NULL;
    if (use_def) { envc = 5; }
    if (argc > MAXARG - 1) argc = MAXARG - 1;
    if (envc > MAXARG - 1) envc = MAXARG - 1;
    u64 total = 0;
    for (int i = 0; i < envc; i++) total += strlen(use_def ? defenv[i] : envp[i]) + 1;
    for (int i = 0; i < argc; i++) total += strlen(argv[i]) + 1;
    if (total > USTACK_SIZE / 4) { kfree(uargv); return -E2BIG; }
    const char *execfn = path;
    u64 efl = strlen(execfn) + 1;
    sp -= efl;
    u64 execfn_va = sp;
    r = tk_put_user(mm, sp, execfn, efl);
    for (int i = envc - 1; i >= 0 && !r; i--) {
        const char *s = use_def ? defenv[i] : envp[i];
        u64 l = strlen(s) + 1;
        sp -= l;
        r = tk_put_user(mm, sp, s, l);
        uenvp[i] = sp;
    }
    for (int i = argc - 1; i >= 0 && !r; i--) {
        u64 l = strlen(argv[i]) + 1;
        sp -= l;
        r = tk_put_user(mm, sp, argv[i], l);
        uargv[i] = sp;
    }
    sp &= ~15ULL;
    sp -= 16;
    u64 randp = sp;
    u64 rb[2] = {tk_rand(), tk_rand()};
    if (!r) r = tk_put_user(mm, randp, rb, 16);
    static const char platform[] = "x86_64";
    sp -= 16;
    u64 platp = sp;
    if (!r) r = tk_put_user(mm, platp, platform, sizeof platform);
    u32 uid = current ? current->uid : 0, gid = current ? current->gid : 0;
    u64 aux[][2] = {{3, si->phdr}, {4, si->phent}, {5, si->phnum}, {6, PAGE}, {7, si->base}, {8, 0}, {9, si->entry},
                    {11, uid}, {12, uid}, {13, gid}, {14, gid}, {15, platp}, {16, 0x178bfbff}, {17, 100}, {23, 0},
                    {25, randp}, {31, execfn_va}, {0, 0}};
    int naux = (int)(sizeof aux / sizeof aux[0]);
    u64 words = 1 + (u64)(argc + 1) + (u64)(envc + 1) + (u64)naux * 2;
    sp -= words * 8;
    sp &= ~15ULL;
    if (!r) {
        u64 *p = buf;
        *p++ = (u64)argc;
        for (int i = 0; i < argc; i++) *p++ = uargv[i];
        *p++ = 0;
        for (int i = 0; i < envc; i++) *p++ = uenvp[i];
        *p++ = 0;
        for (int i = 0; i < naux; i++) { *p++ = aux[i][0]; *p++ = aux[i][1]; }
        r = tk_put_user(mm, sp, buf, (u64)(p - buf) * 8);
    }
    kfree(uargv);
    if (!r) *sp_out = sp;
    return r;
}

extern int g_strace;
int elf_load(const char *path, int argc, char **argv, int envc, char **envp, struct exec_info *out, int depth) {
    if (depth > 4) return -ELOOP;
    int err = 0;
    struct inode *ino = tk_find_exec(path, &err);
    if (!ino) return err;
    u8 hdr[256];
    int hn = ino_read(ino, 0, hdr, sizeof hdr - 1);
    if (hn >= 2 && hdr[0] == '#' && hdr[1] == '!') { /* script */
        hdr[hn] = 0;
        char *p = (char *)hdr + 2, *nl = memchr(p, '\n', (u64)hn - 2);
        if (nl) *nl = 0;
        while (*p == ' ' || *p == '\t') p++;
        char *interp = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        char *arg = NULL;
        if (*p) {
            *p++ = 0;
            while (*p == ' ' || *p == '\t') p++;
            if (*p) arg = p;
        }
        if (!*interp) { iput(ino); return -ENOEXEC; }
        char **nav = kmalloc(sizeof(char *) * MAXARG); /* heap, not stack: the kernel stack is only 32 KiB */
        if (!nav) { iput(ino); return -ENOMEM; }
        int n = 0;
        nav[n++] = interp;
        if (arg) nav[n++] = arg;
        nav[n++] = (char *)path;
        for (int i = 1; i < argc && n < MAXARG - 1; i++) nav[n++] = argv[i];
        nav[n] = NULL;
        char ipath[160];
        strncpy0(ipath, interp, sizeof ipath);
        iput(ino);
        int r = elf_load(ipath, n, nav, envc, envp, out, depth + 1);
        kfree(nav);
        if (!r) strncpy0(out->exe, path, sizeof out->exe);
        return r;
    }

    if (hn >= 2 && hdr[0] == 'M' && hdr[1] == 'Z') { /* Windows PE */
        int pr = pe_load(ino, path, argc, argv, envc, envp, out);
        iput(ino);
        if (!pr) strncpy0(out->exe, path, sizeof out->exe);
        return pr;
    }
    if (hn >= 4 && hdr[0] == 0xCF && hdr[1] == 0xFA && hdr[2] == 0xED && hdr[3] == 0xFE) { /* Mach-O 64-bit */
        int mr = macho_load(ino, path, argc, argv, envc, envp, out);
        iput(ino);
        if (!mr) strncpy0(out->exe, path, sizeof out->exe);
        return mr;
    }

    struct ehdr e;
    static u8 phs[56 * 32];
    struct ehdr ie;
    static u8 iphs[56 * 32];
    int r = read_hdrs(ino, &e, phs, sizeof phs);
    if (r) { iput(ino); return r; }
    int abi = elf_abi(ino, &e, phs);
    if (!abi_compiled(abi)) { iput(ino); return -ENOEXEC; }
    struct mm *mm = mm_new();
    if (!mm) { iput(ino); return -ENOMEM; }
    struct loaded L, I;
    memset(&I, 0, sizeof I);
    r = map_image(mm, ino, &e, phs, UEXE_PIE, &L);
    struct inode *iino = NULL;
    if (!r && L.has_interp) {
        int ierr = 0;
        iino = tk_find_exec(L.interp, &ierr);
        if (!iino) r = ierr == -ENOENT ? -ENOENT : ierr;
        else {
            r = read_hdrs(iino, &ie, iphs, sizeof iphs);
            if (!r) r = map_image(mm, iino, &ie, iphs, UINTERP, &I);
        }
    }
    if (r) {
        mm_put(mm);
        iput(ino);
        if (iino) iput(iino);
        return r;
    }
    u64 start = L.has_interp ? I.entry : L.entry;
    u64 interp_base = L.has_interp ? I.base : 0;

    /* brk right after the image */
    u64 brk0 = (L.end + PAGE - 1) & ~(PAGE - 1);
    mm->brk_start = mm->brk = brk0;
    if (g_strace) kprintf("elf: %s end=%llx brk0=%llx entry=%llx interp=%llx\n", path, L.end, brk0, start, interp_base);
    mm->brk_limit = (brk0 < ULOW_HI) ? ULOW_HI - 0x10000 : UINTERP - PAGE;

    struct stack_in si = {L.phdr_addr, L.phent, L.phnum, interp_base, L.entry};
    u64 sp = 0;
    r = tk_build_stack(mm, path, argc, argv, envc, envp, &si, &sp);
    if (r) { mm_put(mm); iput(ino); if (iino) iput(iino); return r; }
    iput(ino);
    if (iino) iput(iino);
    out->mm = mm;
    out->entry = start;
    out->sp = sp;
    strncpy0(out->exe, path, sizeof out->exe);
    out->abi = abi;
    memset(out->abi_a, 0, sizeof out->abi_a);
    out->rdi = out->rsi = 0;
    if (abi == ABI_ZIRCON) { out->rdi = 1; /* bootstrap channel handle (TinyKuznixOS: opaque, no handle table) */ }
    return 0;
}
