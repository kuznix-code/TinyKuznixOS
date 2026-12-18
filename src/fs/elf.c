/* TinyKuznixOS - ELF64 loader: static, PIE and dynamic (PT_INTERP, e.g. musl's ld.so), #! scripts */
#include "../tk.h"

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

static struct inode *find_exec(const char *path, int *err) {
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

static int put_user_bytes(struct mm *mm, u64 va, const void *src, u64 n) {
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

extern int g_strace;
#define MAXARG 512
int elf_load(const char *path, int argc, char **argv, int envc, char **envp, struct exec_info *out, int depth) {
    if (depth > 4) return -ELOOP;
    int err = 0;
    struct inode *ino = find_exec(path, &err);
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

    struct ehdr e;
    static u8 phs[56 * 32];
    struct ehdr ie;
    static u8 iphs[56 * 32];
    int r = read_hdrs(ino, &e, phs, sizeof phs);
    if (r) { iput(ino); return r; }
    struct mm *mm = mm_new();
    if (!mm) { iput(ino); return -ENOMEM; }
    struct loaded L, I;
    memset(&I, 0, sizeof I);
    r = map_image(mm, ino, &e, phs, UEXE_PIE, &L);
    struct inode *iino = NULL;
    if (!r && L.has_interp) {
        int ierr = 0;
        iino = find_exec(L.interp, &ierr);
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

    /* stack */
    u64 sbase = USTACK_TOP - USTACK_SIZE;
    r = mm_map(mm, sbase, USTACK_SIZE + PAGE, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE | MAP_ANON | VM_STACK, NULL, 0, 0, NULL);
    if (r) { mm_put(mm); iput(ino); if (iino) iput(iino); return r; }
    u64 sp = USTACK_TOP + PAGE; /* top of the mapped stack area (one guard-free page above USTACK_TOP) */
    static const char *defenv[] = {"PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", "HOME=/root",
                                   "TERM=linux", "USER=root", "SHELL=/bin/sh", NULL};
    /* uargv / uenvp / buf are ~17 KiB: they live on the heap (a script exec runs elf_load twice and the kernel stack is 32 KiB) */
    u64 *uargv = kmalloc(sizeof(u64) * (2 * MAXARG + MAXARG * 2 + 64));
    if (!uargv) { mm_put(mm); iput(ino); if (iino) iput(iino); return -ENOMEM; }
    u64 *uenvp = uargv + MAXARG;
    u64 *buf = uenvp + MAXARG;
    int use_def = envp == NULL;
    if (use_def) { envc = 5; }
    if (argc > MAXARG - 1) argc = MAXARG - 1;
    if (envc > MAXARG - 1) envc = MAXARG - 1;
    u64 total = 0;
    for (int i = 0; i < envc; i++) total += strlen(use_def ? defenv[i] : envp[i]) + 1;
    for (int i = 0; i < argc; i++) total += strlen(argv[i]) + 1;
    if (total > USTACK_SIZE / 4) { kfree(uargv); mm_put(mm); iput(ino); if (iino) iput(iino); return -E2BIG; }
    const char *execfn = path;
    u64 efl = strlen(execfn) + 1;
    sp -= efl;
    u64 execfn_va = sp;
    r = put_user_bytes(mm, sp, execfn, efl);
    for (int i = envc - 1; i >= 0 && !r; i--) {
        const char *s = use_def ? defenv[i] : envp[i];
        u64 l = strlen(s) + 1;
        sp -= l;
        r = put_user_bytes(mm, sp, s, l);
        uenvp[i] = sp;
    }
    for (int i = argc - 1; i >= 0 && !r; i--) {
        u64 l = strlen(argv[i]) + 1;
        sp -= l;
        r = put_user_bytes(mm, sp, argv[i], l);
        uargv[i] = sp;
    }
    sp &= ~15ULL;
    sp -= 16;
    u64 randp = sp;
    u64 rb[2] = {tk_rand(), tk_rand()};
    if (!r) r = put_user_bytes(mm, randp, rb, 16);
    static const char platform[] = "x86_64";
    sp -= 16;
    u64 platp = sp;
    if (!r) r = put_user_bytes(mm, platp, platform, sizeof platform);
    u32 uid = current ? current->uid : 0, gid = current ? current->gid : 0;
    u64 aux[][2] = {{3, L.phdr_addr}, {4, L.phent}, {5, L.phnum}, {6, PAGE}, {7, interp_base}, {8, 0}, {9, L.entry},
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
        r = put_user_bytes(mm, sp, buf, (u64)(p - buf) * 8);
    }
    kfree(uargv);
    if (r) { mm_put(mm); iput(ino); if (iino) iput(iino); return r; }
    iput(ino);
    if (iino) iput(iino);
    out->mm = mm;
    out->entry = start;
    out->sp = sp;
    strncpy0(out->exe, path, sizeof out->exe);
    return 0;
}
