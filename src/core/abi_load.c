/* TinyKuznixOS - foreign executable loaders: Windows PE32+ (x86-64) and Mach-O (x86-64).
 *
 * Both are *static-only*: there is no ntdll/kernel32 and no dyld.  A PE's imports are bound to kernel-implemented thunks (see abi.h);
 * a Mach-O must be freestanding (LC_UNIXTHREAD entry, no LC_LOAD_DYLIB / LC_MAIN).  Segments are copied into anonymous memory (not
 * file-mapped) so relocation and per-section permissions are simple. */
#include "abi.h"

static int in_window(u64 lo, u64 hi) {
    return (lo >= ULOW_LO && hi <= ULOW_HI) || (lo >= UHI_LO && hi > lo);
}

/* copy file bytes [foff, foff+len) to user va in mm */
static int load_range(struct mm *mm, struct inode *ino, u64 foff, u64 va, u64 len) {
    static u8 buf[4096];
    while (len) {
        u64 c = len > sizeof buf ? sizeof buf : len;
        int n = ino_read(ino, foff, buf, c);
        if (n <= 0) return -ENOEXEC;
        int r = tk_put_user(mm, va, buf, (u64)n);
        if (r) return r;
        foff += (u64)n; va += (u64)n; len -= (u64)n;
    }
    return 0;
}

static u32 rd32(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }
static u16 rd16(const u8 *p) { u16 v; memcpy(&v, p, 2); return v; }
static u64 rd64(const u8 *p) { u64 v; memcpy(&v, p, 8); return v; }

#if CONFIG_ABI_WINDOWS
#define PE_STUB_PAGES_MAX 16
#define PE_THUNK 16
#define PE_HDR_MAX 65536

static void make_thunk(u8 *p, u32 nr, int from_eax) {
    int o = 0;
    memset(p, 0xCC, PE_THUNK);
    if (from_eax) { p[o++] = 0x89; p[o++] = 0xC1; } /* mov ecx, eax: the entry point's return value becomes the exit code */
    p[o++] = 0x4C; p[o++] = 0x8B; p[o++] = 0xD1;    /* mov r10, rcx */
    p[o++] = 0xB8; memcpy(p + o, &nr, 4); o += 4;   /* mov eax, nr */
    p[o++] = 0x0F; p[o++] = 0x05;                   /* syscall */
    p[o++] = 0xC3;                                  /* ret */
}

int pe_load(struct inode *ino, const char *path, int argc, char **argv, int envc, char **envp, struct exec_info *out) {
    if (!CONFIG_ABI_WINDOWS) return -ENOEXEC;
    u8 *h = kmalloc(PE_HDR_MAX);
    if (!h) return -ENOMEM;
    int hn = ino_read(ino, 0, h, PE_HDR_MAX);
    int r = -ENOEXEC;
    struct mm *mm = NULL;
    u8 *stub = NULL;
    if (hn < 0x100) goto fail;
    u32 pe = rd32(h + 0x3c);
    if (pe + 24 + 240 > (u32)hn || rd32(h + pe) != 0x00004550) goto fail;
    const u8 *coff = h + pe + 4, *opt = h + pe + 24;
    if (rd16(coff) != 0x8664 || rd16(opt) != 0x20b) goto fail; /* x86-64, PE32+ only */
    u32 nsec = rd16(coff + 2), optsz = rd16(coff + 16), chars = rd16(coff + 18);
    u32 entry_rva = rd32(opt + 16), salign = rd32(opt + 32), size_img = rd32(opt + 56), size_hdr = rd32(opt + 60);
    u64 ibase = rd64(opt + 24);
    u32 ndd = rd32(opt + 108);
    if (!(chars & 0x0002) || !nsec || nsec > 96 || size_img < 0x1000 || size_img > (256u << 20) || size_hdr > (u32)hn) goto fail;
    if (salign < 0x1000) salign = 0x1000;
    const u8 *dd = opt + 112;
    u32 imp_rva = ndd > 1 ? rd32(dd + 8) : 0, rel_rva = ndd > 5 ? rd32(dd + 40) : 0, rel_sz = ndd > 5 ? rd32(dd + 44) : 0;
    const u8 *sh = h + pe + 24 + optsz;
    if ((u64)(sh - h) + (u64)nsec * 40 > (u64)hn) goto fail;
    u64 isz = ((u64)size_img + PAGE - 1) & ~(PAGE - 1);

    u64 base = ibase;
    if (!in_window(ibase, ibase + isz + 0x20000)) {
        if (!rel_rva || !rel_sz) { r = -ENOEXEC; goto fail; } /* cannot move an image without relocations */
        base = UEXE_PIE;
    }
    mm = mm_new();
    if (!mm) { r = -ENOMEM; goto fail; }
    u64 stub_sz = (u64)PE_STUB_PAGES_MAX * PAGE;
    r = mm_map(mm, base, isz + stub_sz + PAGE, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE | MAP_ANON, NULL, 0, 0, NULL);
    if (r) goto fail;
    if ((r = load_range(mm, ino, 0, base, size_hdr))) goto fail;
    for (u32 i = 0; i < nsec; i++) {
        const u8 *s = sh + i * 40;
        u32 va = rd32(s + 12), raw = rd32(s + 16), ptr = rd32(s + 20);
        if (!raw || !ptr) continue;
        u32 vs = rd32(s + 8);
        if (vs && vs < raw) raw = vs;
        if ((u64)va + raw > isz) { r = -ENOEXEC; goto fail; }
        if ((r = load_range(mm, ino, ptr, base + va, raw))) goto fail;
    }
    /* base relocations */
    u64 delta = base - ibase;
    if (delta && rel_rva) {
        u32 off = 0;
        while (off + 8 <= rel_sz) {
            u32 hd[2];
            if (tk_get_user(mm, base + rel_rva + off, hd, 8)) { r = -ENOEXEC; goto fail; }
            if (hd[1] < 8) break;
            u32 cnt = (hd[1] - 8) / 2;
            for (u32 k = 0; k < cnt; k++) {
                u16 e;
                if (tk_get_user(mm, base + rel_rva + off + 8 + k * 2, &e, 2)) { r = -ENOEXEC; goto fail; }
                u32 type = e >> 12, rva = hd[0] + (e & 0xfff);
                u64 where = base + rva;
                if (type == 10) { u64 v; if (tk_get_user(mm, where, &v, 8)) { r = -ENOEXEC; goto fail; } v += delta; tk_put_user(mm, where, &v, 8); }
                else if (type == 3) { u32 v; if (tk_get_user(mm, where, &v, 4)) { r = -ENOEXEC; goto fail; } v += (u32)delta; tk_put_user(mm, where, &v, 4); }
                else if (type != 0) { r = -ENOEXEC; goto fail; }
            }
            off += hd[1];
        }
    }
    /* imports -> thunks */
    stub = kzalloc(stub_sz);
    if (!stub) { r = -ENOMEM; goto fail; }
    u64 stubva = base + isz;
    u32 nth = 0;
    make_thunk(stub, (u32)win_shim_exit(), 1); nth++;      /* thunk 0: what the entry point returns into */
    make_thunk(stub + PE_THUNK, (u32)win_shim_missing(), 0); nth++;
    char nm[96];
    for (u32 d = 0; imp_rva; d++) {
        u8 id[20];
        if (tk_get_user(mm, base + imp_rva + d * 20, id, 20)) { r = -ENOEXEC; goto fail; }
        u32 oft = rd32(id), nrva = rd32(id + 12), ft = rd32(id + 16);
        if (!nrva && !ft) break;
        if (!oft) oft = ft;
        for (u32 k = 0;; k++) {
            u64 ent;
            if (tk_get_user(mm, base + oft + k * 8, &ent, 8)) { r = -ENOEXEC; goto fail; }
            if (!ent) break;
            u32 nr = (u32)win_shim_missing();
            if (!(ent >> 63)) {
                int n = 0;
                u8 c;
                while (n < (int)sizeof nm - 1 && !tk_get_user(mm, base + (ent & 0x7fffffff) + 2 + (u64)n, &c, 1) && c) nm[n++] = (char)c;
                nm[n] = 0;
                int v = win_nt_lookup(nm);
                if (v < 0) v = win_shim_lookup(nm);
                if (v >= 0) nr = (u32)v;
            }
            if ((nth + 1) * PE_THUNK > stub_sz) { r = -ENOEXEC; goto fail; }
            make_thunk(stub + nth * PE_THUNK, nr, 0);
            u64 addr = stubva + (u64)nth * PE_THUNK;
            nth++;
            tk_put_user(mm, base + ft + k * 8, &addr, 8);
        }
    }
    /* command line (ANSI + UTF-16) in the data page after the stub */
    u64 datava = stubva + stub_sz;
    char cmd[1024];
    int cl = 0;
    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        int q = 0;
        for (const char *s = a; *s; s++) if (*s == ' ') q = 1;
        if (i) { if (cl < 1020) cmd[cl++] = ' '; }
        if (q && cl < 1020) cmd[cl++] = '"';
        while (*a && cl < 1020) cmd[cl++] = *a++;
        if (q && cl < 1020) cmd[cl++] = '"';
    }
    cmd[cl] = 0;
    tk_put_user(mm, datava, cmd, (u64)cl + 1);
    for (int i = 0; i <= cl; i++) { u16 w = (u8)cmd[i]; tk_put_user(mm, datava + 1024 + (u64)i * 2, &w, 2); }
    /* final protections: sections get their own, stub RX, data RW */
    if ((r = tk_put_user(mm, stubva, stub, (u64)nth * PE_THUNK))) goto fail;
    mm_protect(mm, stubva, stub_sz, PROT_READ | PROT_EXEC);
    for (u32 i = 0; i < nsec; i++) {
        const u8 *s = sh + i * 40;
        u32 va = rd32(s + 12), vs = rd32(s + 8), ch = rd32(s + 36);
        if (!vs) vs = rd32(s + 16);
        u32 prot = ((ch & 0x40000000) ? PROT_READ : 0) | ((ch & 0x80000000) ? PROT_WRITE : 0) | ((ch & 0x20000000) ? PROT_EXEC : 0);
        if (!prot || (va & (PAGE - 1)) || (u64)va + vs > isz) continue;
        mm_protect(mm, base + va, ((u64)vs + PAGE - 1) & ~(PAGE - 1), prot ? prot : PROT_READ);
    }
    mm->brk_start = mm->brk = datava + PAGE;
    mm->brk_limit = mm->brk;
    struct stack_in si = {0, 0, 0, 0, base + entry_rva};
    u64 sp = 0;
    if ((r = tk_build_stack(mm, path, argc, argv, envc, envp, &si, &sp))) goto fail;
    sp -= 0x48; /* Win64: rsp = 8 mod 16 at entry, 32 bytes of shadow space above the return address */
    u64 ret = stubva;
    if ((r = tk_put_user(mm, sp, &ret, 8))) goto fail;
    kfree(stub); kfree(h);
    out->mm = mm;
    out->entry = base + entry_rva;
    out->sp = sp;
    out->abi = ABI_WINDOWS;
    memset(out->abi_a, 0, sizeof out->abi_a);
    out->abi_a[0] = base; out->abi_a[1] = stubva; out->abi_a[4] = datava;
    out->rdi = out->rsi = 0;
    return 0;
fail:
    if (mm) mm_put(mm);
    kfree(stub); kfree(h);
    return r;
}
#else
int pe_load(struct inode *ino, const char *path, int argc, char **argv, int envc, char **envp, struct exec_info *out) {
    (void)ino; (void)path; (void)argc; (void)argv; (void)envc; (void)envp; (void)out;
    return -ENOEXEC;
}
#endif

#if CONFIG_ABI_DARWIN
int macho_load(struct inode *ino, const char *path, int argc, char **argv, int envc, char **envp, struct exec_info *out) {
    u8 *h = kmalloc(16384);
    if (!h) return -ENOMEM;
    int hn = ino_read(ino, 0, h, 16384);
    int r = -ENOEXEC;
    struct mm *mm = NULL;
    if (hn < 32 || rd32(h) != 0xfeedfacf || rd32(h + 4) != 0x01000007) goto fail; /* x86_64 only */
    u32 ftype = rd32(h + 12), ncmds = rd32(h + 16), szcmds = rd32(h + 20), flags = rd32(h + 24);
    if (ftype != 2 || 32 + szcmds > (u32)hn) goto fail;
    u64 lo = ~0ULL, hi = 0, rip = 0;
    int have_entry = 0;
    u32 off = 32;
    for (u32 i = 0; i < ncmds; i++) { /* pass 1: extent and entry */
        if (off + 8 > 32 + szcmds) goto fail;
        u32 cmd = rd32(h + off), sz = rd32(h + off + 4);
        if (sz < 8 || off + sz > 32 + szcmds) goto fail;
        if (cmd == 0x19) {
            u64 va = rd64(h + off + 24), vsz = rd64(h + off + 32);
            u32 initprot = rd32(h + off + 60);
            if (initprot || rd64(h + off + 48)) { if (va < lo) lo = va; if (va + vsz > hi) hi = va + vsz; }
        } else if (cmd == 0x5) {
            if (rd32(h + off + 8) != 4 || sz < 16 + 17 * 8) goto fail;
            rip = rd64(h + off + 16 + 16 * 8); have_entry = 1;
        } else if (cmd == 0x80000028 || cmd == 0xc || cmd == 0x8000001f || cmd == 0xd || cmd == 0x1a) goto fail; /* LC_MAIN / dylib / dylinker: needs dyld */
        off += sz;
    }
    if (!have_entry || lo >= hi) goto fail;
    u64 slide = 0;
    if (flags & 0x200000) slide = UEXE_PIE - (lo & ~(PAGE - 1));
    else if (!in_window(lo, hi)) goto fail; /* the classic 4 GiB base does not fit this kernel's address windows */
    mm = mm_new();
    if (!mm) { r = -ENOMEM; goto fail; }
    off = 32;
    u64 top = 0;
    for (u32 i = 0; i < ncmds; i++) {
        u32 cmd = rd32(h + off), sz = rd32(h + off + 4);
        if (cmd == 0x19) {
            u64 va = rd64(h + off + 24) + slide, vsz = rd64(h + off + 32), foff = rd64(h + off + 40), fsz = rd64(h + off + 48);
            u32 prot = rd32(h + off + 60);
            if (prot && vsz) {
                u64 s = va & ~(PAGE - 1), e = (va + vsz + PAGE - 1) & ~(PAGE - 1);
                r = mm_map(mm, s, e - s, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE | MAP_ANON, NULL, 0, 0, NULL);
                if (r) goto fail;
                if (fsz > vsz) fsz = vsz;
                if (fsz && (r = load_range(mm, ino, foff, va, fsz))) goto fail;
                u32 p = ((prot & 1) ? PROT_READ : 0) | ((prot & 2) ? PROT_WRITE : 0) | ((prot & 4) ? PROT_EXEC : 0);
                mm_protect(mm, s, e - s, p);
                if (e > top) top = e;
            }
        }
        off += sz;
    }
    mm->brk_start = mm->brk = top;
    mm->brk_limit = in_window(top, top + 1) && top < ULOW_HI ? ULOW_HI - 0x10000 : top + (64u << 20);
    struct stack_in si = {0, 0, 0, 0, rip + slide};
    u64 sp = 0;
    if ((r = tk_build_stack(mm, path, argc, argv, envc, envp, &si, &sp))) goto fail;
    kfree(h);
    out->mm = mm;
    out->entry = rip + slide;
    out->sp = sp;
    out->abi = ABI_DARWIN;
    memset(out->abi_a, 0, sizeof out->abi_a);
    out->rdi = out->rsi = 0;
    return 0;
fail:
    if (mm) mm_put(mm);
    kfree(h);
    return r;
}
#else
int macho_load(struct inode *ino, const char *path, int argc, char **argv, int envc, char **envp, struct exec_info *out) {
    (void)ino; (void)path; (void)argc; (void)argv; (void)envc; (void)envp; (void)out;
    return -ENOEXEC;
}
#endif
