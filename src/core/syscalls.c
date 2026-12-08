/* TinyKuznixOS - Linux x86_64 syscall compatibility shim */
#include "../tk.h"

struct sysregs { u64 user_rsp, r11, rcx, r9, r8, r10, rdx, rsi, rdi, rax; };

#define E_PERM 1
#define E_NOENT 2
#define E_BADF 9
#define E_NOMEM 12
#define E_FAULT 14
#define E_NOTDIR 20
#define E_ISDIR 21
#define E_INVAL 22
#define E_NOTTY 25
#define E_ROFS 30
#define E_NOSYS 38
#define E_NOEXEC 8

enum { F_FREE, F_TTY, F_FILE, F_DIR, F_NULL, F_ZERO };
struct fd { int type; const u8 *data; u64 size, pos; char path[128]; };
#define NFD 32
static struct fd fds[NFD];
static char cwd[128] = "/";
struct bootinfo *g_bi;
u64 tk_rand(void);

/* termios (kernel layout, 36 bytes) */
static struct ktermios { u32 iflag, oflag, cflag, lflag; u8 line, cc[19]; } tio = {0x500, 5, 0xBF, 0x8A3B, 0, {3, 28, 127, 21, 4, 0, 1}};
#define ICANON 2
#define ECHO 8

void sys_init(struct bootinfo *bi) {
    g_bi = bi;
    for (int i = 0; i < NFD; i++) fds[i].type = F_FREE;
    for (int i = 0; i < 3; i++) fds[i].type = F_TTY;
    cwd[0] = '/'; cwd[1] = 0;
}

static int uok(u64 p, u64 n) { return p >= USER_LO && p + n >= p && p + n <= USER_HI; }

static int copy_str(u64 up, char *out, int max) {
    for (int i = 0; i < max; i++) {
        if (!uok(up + i, 1)) return -E_FAULT;
        out[i] = *(const char *)(up + i);
        if (!out[i]) return 0;
    }
    return -36; /* ENAMETOOLONG */
}

/* make absolute normalized path from (base, rel) */
static void resolve(const char *base, const char *rel, char *out) {
    char tmp[256];
    int n = 0;
    if (rel[0] != '/') {
        for (const char *b = base; *b && n < 120; b++) tmp[n++] = *b;
        tmp[n++] = '/';
    }
    for (const char *r = rel; *r && n < 250; r++) tmp[n++] = *r;
    tmp[n] = 0;
    int o = 0;
    out[o++] = '/';
    for (char *p = tmp; *p;) {
        while (*p == '/') p++;
        char *q = p;
        while (*q && *q != '/') q++;
        int L = (int)(q - p);
        if (L == 0) break;
        if (L == 1 && p[0] == '.') { }
        else if (L == 2 && p[0] == '.' && p[1] == '.') {
            if (o > 1) { o--; while (o > 1 && out[o - 1] != '/') o--; }
        } else {
            if (o > 1) out[o++] = '/';
            for (int i = 0; i < L && o < 126; i++) out[o++] = p[i];
        }
        p = q;
    }
    out[o] = 0;
}

static int fd_alloc(void) {
    for (int i = 3; i < NFD; i++) if (fds[i].type == F_FREE) return i;
    return -1;
}

/* ---- tty ---- */
static char line[256];
static int llen, lpos, lready;

static void echo(const char *s, int n) {
    if (tio.lflag & ECHO) {
        for (int i = 0; i < n; i++) serial_putc(s[i]);
        term_write(s, n);
    }
}

static int wait_key(void) {
    for (;;) {
        input_poll();
        int c = kbd_getc();
        if (c >= 0) return c;
        gui_idle();
        cpu_relax();
    }
}

static long tty_read(char *buf, u64 n) {
    if (!(tio.lflag & ICANON)) {
        u64 got = 0;
        buf[got++] = (char)wait_key();
        while (got < n) {
            input_poll();
            int c = kbd_getc();
            if (c < 0) break;
            buf[got++] = (char)c;
        }
        return (long)got;
    }
    if (!lready) {
        llen = lpos = 0;
        for (;;) {
            int c = wait_key();
            if (c == '\r') c = '\n';
            if (c == 3) { echo("^C\n", 3); llen = 0; line[llen++] = '\n'; lready = 1; break; }
            if (c == 4) { lready = 1; break; }
            if (c == 8 || c == 127) {
                if (llen > 0) { llen--; echo("\b \b", 3); }
                continue;
            }
            if (c == 0x1b) { /* swallow escape sequences in cooked mode */
                wait_key(); wait_key();
                continue;
            }
            if (llen < (int)sizeof line - 1 && (c == '\n' || c == '\t' || (c >= 32 && c < 127))) {
                line[llen++] = (char)c;
                char ch = (char)c;
                echo(&ch, 1);
                if (c == '\n') { lready = 1; break; }
            }
        }
    }
    u64 avail = (u64)(llen - lpos);
    if (avail > n) avail = n;
    memcpy(buf, line + lpos, avail);
    lpos += (int)avail;
    if (lpos >= llen) lready = 0, llen = lpos = 0;
    return (long)avail;
}

static void tty_write(const char *b, u64 n) {
    char tmp[256];
    while (n) {
        u64 c = n > sizeof tmp ? sizeof tmp : n;
        memcpy(tmp, b, c);
        for (u64 i = 0; i < c; i++) serial_putc(tmp[i]);
        term_write(tmp, (int)c);
        b += c; n -= c;
    }
}

static void sleep_ms(u64 ms) {
    u64 end = uptime_ms() + ms;
    while (uptime_ms() < end) { gui_idle(); cpu_relax(); }
}

/* ---- stat ---- */
static void fill_stat(u64 *st, int isdir, u64 size, int chr) {
    memset(st, 0, 144);
    st[1] = 1;                                   /* st_ino */
    st[2] = 1;                                   /* st_nlink */
    ((u32 *)st)[6] = chr ? 020666 : (isdir ? 040755 : 0100755); /* st_mode (byte 24) */
    st[5] = chr ? 0x500 : 0;                     /* st_rdev (byte 40) */
    st[6] = size;                                /* st_size (byte 48) */
    st[7] = 4096;                                /* st_blksize */
    st[8] = (size + 511) / 512;                  /* st_blocks */
}

static long do_stat_path(const char *abs, u64 buf) {
    if (!uok(buf, 144)) return -E_FAULT;
    const u8 *d; u64 n; int isdir;
    if (!strcmp(abs, "/dev/tty") || !strcmp(abs, "/dev/console") || !strcmp(abs, "/dev/null")) {
        fill_stat((u64 *)buf, 0, 0, 1);
        return 0;
    }
    if (!strcmp(abs, "/dev")) { fill_stat((u64 *)buf, 1, 0, 0); return 0; }
    if (tar_lookup(abs, &d, &n, &isdir)) return -E_NOENT;
    fill_stat((u64 *)buf, isdir, n, 0);
    return 0;
}

static long do_open(const char *base, u64 upath, u64 flags) {
    char rel[200], abs[200];
    long r = copy_str(upath, rel, sizeof rel);
    if (r) return r;
    resolve(base, rel, abs);
    int fd = fd_alloc();
    if (fd < 0) return -24;
    struct fd *f = &fds[fd];
    memset(f, 0, sizeof *f);
    int i = 0;
    while (abs[i] && i < 127) f->path[i] = abs[i], i++;
    if (!strcmp(abs, "/dev/tty") || !strcmp(abs, "/dev/console")) { f->type = F_TTY; return fd; }
    if (!strcmp(abs, "/dev/null")) { f->type = F_NULL; return fd; }
    if (!strcmp(abs, "/dev/zero")) { f->type = F_ZERO; return fd; }
    const u8 *d; u64 n; int isdir;
    if (tar_lookup(abs, &d, &n, &isdir)) return -E_NOENT;
    if ((flags & 3) || (flags & 0x40) || (flags & 0x200)) return -E_ROFS;
    f->data = d; f->size = n; f->pos = 0; f->type = isdir ? F_DIR : F_FILE;
    return fd;
}

static long do_getdents(struct fd *f, u64 buf, u64 cnt) {
    if (f->type != F_DIR) return -E_NOTDIR;
    if (!uok(buf, cnt)) return -E_FAULT;
    u64 off = 0;
    for (;;) {
        char name[64]; int isdir = 1;
        u64 idx = f->pos;
        if (idx == 0) { name[0] = '.'; name[1] = 0; }
        else if (idx == 1) { name[0] = '.'; name[1] = '.'; name[2] = 0; }
        else if (tar_readdir(f->path, idx - 2, name, &isdir)) break;
        u64 nl = strlen(name) + 1;
        u64 rl = (19 + nl + 7) & ~7ULL;
        if (off + rl > cnt) break;
        u8 *e = (u8 *)(buf + off);
        memset(e, 0, rl);
        *(u64 *)e = idx + 1;
        *(u64 *)(e + 8) = idx + 1;
        *(u16 *)(e + 16) = (u16)rl;
        e[18] = isdir ? 4 : 8;
        memcpy(e + 19, name, nl);
        off += rl;
        f->pos++;
    }
    return (long)off;
}

/* ---- memory ---- */
static u64 pgup(u64 v) { return (v + 4095) & ~4095ULL; }

static long do_mmap(u64 addr, u64 len, u64 prot, u64 flags, long fdn, u64 off) {
    (void)prot;
    if (!len) return -E_INVAL;
    if (len > USER_HI) return -E_NOMEM;
    len = pgup(len);
    int fixed = flags & 0x10, anon = flags & 0x20;
    if (!fixed) {
        addr = u_mmap_next;
        if (len > USER_MMAP_HI - addr) return -E_NOMEM;
        u_mmap_next += len;
    } else if (addr < USER_LO || addr > USER_HI || len > USER_HI - addr || (addr & 4095)) {
        return -E_INVAL;
    }
    vm_unmap_range(addr, addr + len); /* fresh zero pages on demand */
    if (!anon) {
        if (fdn < 0 || fdn >= NFD || fds[fdn].type != F_FILE) return -E_BADF;
        struct fd *f = &fds[fdn];
        if (off < f->size) {
            u64 n = f->size - off;
            if (n > len) n = len;
            for (u64 a = addr; a < addr + pgup(n); a += 4096) if (vm_map_user(a)) return -E_NOMEM;
            memcpy((void *)addr, f->data + off, n);
        }
    }
    return (long)addr;
}

static long do_brk(u64 a) {
    if (a == 0 || a < u_brk_start || a > USER_BRK_LIMIT) return (long)u_brk_cur;
    if (a < u_brk_cur) vm_unmap_range(pgup(a), pgup(u_brk_cur));
    u_brk_cur = a;
    return (long)a;
}

/* ---- time ---- */
static void put_ts(u64 p, int mono, int usec) {
    u64 ms = uptime_ms();
    u64 sec = mono ? ms / 1000 : realtime_sec();
    u64 sub = (ms % 1000) * (usec ? 1000 : 1000000);
    ((u64 *)p)[0] = sec;
    ((u64 *)p)[1] = sub;
}

long tk_syscall_dispatch(struct sysregs *r) {
    u64 a0 = r->rdi, a1 = r->rsi, a2 = r->rdx, a3 = r->r10, a4 = r->r8, a5 = r->r9;
    char path[200], abs[200];
    long rc;
    switch (r->rax) {
    case 0: { /* read */
        if (a0 >= NFD || fds[a0].type == F_FREE) return -E_BADF;
        if (!uok(a1, a2)) return -E_FAULT;
        struct fd *f = &fds[a0];
        if (f->type == F_TTY) return tty_read((char *)a1, a2);
        if (f->type == F_ZERO) { memset((void *)a1, 0, a2); return (long)a2; }
        if (f->type == F_NULL) return 0;
        if (f->type == F_DIR) return -E_ISDIR;
        if (f->pos >= f->size) return 0;
        u64 n = f->size - f->pos;
        if (n > a2) n = a2;
        memcpy((void *)a1, f->data + f->pos, n);
        f->pos += n;
        return (long)n;
    }
    case 1: { /* write */
        if (a0 >= NFD || fds[a0].type == F_FREE) return -E_BADF;
        if (!uok(a1, a2)) return -E_FAULT;
        if (fds[a0].type == F_TTY) tty_write((const char *)a1, a2);
        else if (fds[a0].type == F_NULL) { }
        else return -E_BADF;
        return (long)a2;
    }
    case 20: { /* writev */
        if (a0 >= NFD || fds[a0].type == F_FREE) return -E_BADF;
        long tot = 0;
        for (u64 i = 0; i < a2; i++) {
            if (!uok(a1 + i * 16, 16)) return -E_FAULT;
            u64 b = ((u64 *)a1)[i * 2], n = ((u64 *)a1)[i * 2 + 1];
            if (!uok(b, n)) return -E_FAULT;
            if (fds[a0].type == F_TTY) tty_write((const char *)b, n);
            tot += (long)n;
        }
        return tot;
    }
    case 19: { /* readv */
        if (a0 >= NFD || fds[a0].type == F_FREE) return -E_BADF;
        long tot = 0;
        for (u64 i = 0; i < a2; i++) {
            if (!uok(a1 + i * 16, 16)) return -E_FAULT;
            u64 b = ((u64 *)a1)[i * 2], n = ((u64 *)a1)[i * 2 + 1];
            if (!uok(b, n)) return -E_FAULT;
            struct fd *f = &fds[a0];
            long got;
            if (f->type == F_TTY) got = tty_read((char *)b, n);
            else if (f->type == F_FILE) {
                u64 av = f->pos < f->size ? f->size - f->pos : 0;
                if (av > n) av = n;
                memcpy((void *)b, f->data + f->pos, av);
                f->pos += av; got = (long)av;
            } else got = 0;
            tot += got;
            if (got < (long)n) break;
        }
        return tot;
    }
    case 17: { /* pread64 */
        if (a0 >= NFD || fds[a0].type != F_FILE) return -E_BADF;
        if (!uok(a1, a2)) return -E_FAULT;
        struct fd *f = &fds[a0];
        if (a3 >= f->size) return 0;
        u64 n = f->size - a3;
        if (n > a2) n = a2;
        memcpy((void *)a1, f->data + a3, n);
        return (long)n;
    }
    case 2: return do_open(cwd, a0, a1);
    case 257: { /* openat */
        const char *base = cwd;
        if ((long)a0 >= 0 && a0 < NFD && fds[a0].type == F_DIR) base = fds[a0].path;
        return do_open(base, a1, a2);
    }
    case 3: /* close */
        if (a0 >= NFD || fds[a0].type == F_FREE) return -E_BADF;
        if (a0 >= 3) fds[a0].type = F_FREE;
        return 0;
    case 4: case 6: /* stat, lstat */
        if ((rc = copy_str(a0, path, sizeof path))) return rc;
        resolve(cwd, path, abs);
        return do_stat_path(abs, a1);
    case 5: { /* fstat */
        if (a0 >= NFD || fds[a0].type == F_FREE) return -E_BADF;
        if (!uok(a1, 144)) return -E_FAULT;
        struct fd *f = &fds[a0];
        fill_stat((u64 *)a1, f->type == F_DIR, f->size, f->type == F_TTY || f->type == F_NULL || f->type == F_ZERO);
        return 0;
    }
    case 262: { /* newfstatat */
        if ((rc = copy_str(a1, path, sizeof path))) return rc;
        if (!path[0] && (a3 & 0x1000)) {
            if (a0 >= NFD || fds[a0].type == F_FREE) return -E_BADF;
            struct fd *f = &fds[a0];
            if (!uok(a2, 144)) return -E_FAULT;
            fill_stat((u64 *)a2, f->type == F_DIR, f->size, f->type == F_TTY);
            return 0;
        }
        const char *base = (a0 < NFD && fds[a0].type == F_DIR) ? fds[a0].path : cwd;
        resolve(base, path, abs);
        return do_stat_path(abs, a2);
    }
    case 21: case 269: { /* access, faccessat */
        u64 up = r->rax == 21 ? a0 : a1;
        if ((rc = copy_str(up, path, sizeof path))) return rc;
        resolve(cwd, path, abs);
        const u8 *d; u64 n; int isdir;
        if (!strcmp(abs, "/dev/tty") || !strcmp(abs, "/dev/null")) return 0;
        return tar_lookup(abs, &d, &n, &isdir) ? -E_NOENT : 0;
    }
    case 8: { /* lseek */
        if (a0 >= NFD || fds[a0].type == F_FREE) return -E_BADF;
        struct fd *f = &fds[a0];
        if (f->type != F_FILE && f->type != F_DIR) return -29; /* ESPIPE */
        s64 np = a2 == 0 ? (s64)a1 : a2 == 1 ? (s64)f->pos + (s64)a1 : (s64)f->size + (s64)a1;
        if (np < 0) return -E_INVAL;
        f->pos = (u64)np;
        return np;
    }
    case 217: case 78: /* getdents64 */
        if (a0 >= NFD || fds[a0].type == F_FREE) return -E_BADF;
        return do_getdents(&fds[a0], a1, a2);
    case 9: return do_mmap(a0, a1, a2, a3, (long)a4, a5);
    case 10: return 0; /* mprotect */
    case 11:           /* munmap */
        if (!uok(a0, a1)) return -E_INVAL;
        vm_unmap_range(a0, a0 + pgup(a1));
        return 0;
    case 25: { /* mremap */
        if (a2 <= a1) return (long)a0;
        long n = do_mmap(0, a2, 3, 0x22, -1, 0);
        if (n < 0) return n;
        memcpy((void *)(u64)n, (void *)a0, a1);
        vm_unmap_range(a0, a0 + pgup(a1));
        return n;
    }
    case 12: return do_brk(a0);
    case 28: return 0; /* madvise */
    case 13: case 14: case 131: case 15: return 0; /* sigaction/procmask/sigaltstack/sigreturn */
    case 16: { /* ioctl */
        if (a0 >= NFD || fds[a0].type == F_FREE) return -E_BADF;
        if (fds[a0].type != F_TTY) return -E_NOTTY;
        switch (a1) {
        case 0x5401: if (!uok(a2, 36)) return -E_FAULT; memcpy((void *)a2, &tio, 36); return 0;
        case 0x5402: case 0x5403: case 0x5404:
            if (!uok(a2, 36)) return -E_FAULT;
            memcpy(&tio, (void *)a2, 36);
            return 0;
        case 0x5413: {
            if (!uok(a2, 8)) return -E_FAULT;
            int c, rr; term_size(&c, &rr);
            u16 *w = (u16 *)a2;
            w[0] = (u16)rr; w[1] = (u16)c; w[2] = w[3] = 0;
            return 0;
        }
        case 0x540F: case 0x5410: if (a1 == 0x540F && uok(a2, 4)) *(u32 *)a2 = 1; return 0;
        }
        return -E_NOTTY;
    }
    case 7: { /* poll: report everything ready */
        if (!uok(a0, a1 * 8)) return -E_FAULT;
        for (u64 i = 0; i < a1; i++) ((s16 *)(a0 + i * 8))[3] = ((s16 *)(a0 + i * 8))[2] & 5;
        return (long)a1;
    }
    case 24: return 0;
    case 32: { /* dup */
        if (a0 >= NFD || fds[a0].type == F_FREE) return -E_BADF;
        int n = fd_alloc();
        if (n < 0) return -24;
        fds[n] = fds[a0];
        return n;
    }
    case 33: case 292: { /* dup2 / dup3 */
        if (a0 >= NFD || a1 >= NFD || fds[a0].type == F_FREE) return -E_BADF;
        if (a0 != a1) fds[a1] = fds[a0];
        return (long)a1;
    }
    case 72: /* fcntl */
        if (a0 >= NFD || fds[a0].type == F_FREE) return -E_BADF;
        if (a1 == 0 || a1 == 1030) {
            int n = fd_alloc();
            if (n < 0) return -24;
            fds[n] = fds[a0];
            return n;
        }
        return 0;
    case 35: case 230: { /* nanosleep / clock_nanosleep */
        u64 p = r->rax == 35 ? a0 : a2;
        if (!uok(p, 16)) return -E_FAULT;
        sleep_ms(((u64 *)p)[0] * 1000 + ((u64 *)p)[1] / 1000000);
        return 0;
    }
    case 39: case 110: case 186: return 1; /* getpid getppid gettid */
    case 102: case 104: case 107: case 108: return 0; /* uid/gid */
    case 63: { /* uname */
        if (!uok(a0, 390)) return -E_FAULT;
        char *u = (char *)a0;
        memset(u, 0, 390);
        static const char *f[6] = {"Linux", "tinykuznix", "6.6.0-tinykuznix", TK_NAME " " TK_VERSION, "x86_64", "(none)"};
        for (int i = 0; i < 6; i++) memcpy(u + i * 65, f[i], strlen(f[i]));
        return 0;
    }
    case 79: { /* getcwd */
        u64 l = strlen(cwd) + 1;
        if (a1 < l) return -34;
        if (!uok(a0, l)) return -E_FAULT;
        memcpy((void *)a0, cwd, l);
        return (long)l;
    }
    case 80: { /* chdir */
        if ((rc = copy_str(a0, path, sizeof path))) return rc;
        resolve(cwd, path, abs);
        const u8 *d; u64 n; int isdir;
        if (tar_lookup(abs, &d, &n, &isdir)) return -E_NOENT;
        if (!isdir) return -E_NOTDIR;
        memcpy(cwd, abs, strlen(abs) + 1);
        return 0;
    }
    case 89: case 267: return -E_INVAL; /* readlink */
    case 96: /* gettimeofday */
        if (a0) { if (!uok(a0, 16)) return -E_FAULT; put_ts(a0, 0, 1); }
        return 0;
    case 201: { u64 t = realtime_sec(); if (a0 && uok(a0, 8)) *(u64 *)a0 = t; return (long)t; }
    case 228: /* clock_gettime */
        if (!uok(a1, 16)) return -E_FAULT;
        put_ts(a1, a0 != 0, 0);
        return 0;
    case 229: if (!uok(a1, 16)) return -E_FAULT; ((u64 *)a1)[0] = 0; ((u64 *)a1)[1] = 1000000; return 0;
    case 158: /* arch_prctl */
        if (a0 == 0x1002) { wrmsr(0xC0000100, a1); return 0; }
        if (a0 == 0x1001) return 0;
        if (a0 == 0x1003 && uok(a1, 8)) { *(u64 *)a1 = rdmsr(0xC0000100); return 0; }
        return -E_INVAL;
    case 218: return 1; /* set_tid_address */
    case 273: return 0; /* set_robust_list */
    case 202: return 0; /* futex (single threaded) */
    case 97: case 302: { /* getrlimit / prlimit64 */
        u64 p = r->rax == 97 ? a1 : a3;
        if (p) { if (!uok(p, 16)) return -E_FAULT; ((u64 *)p)[0] = ((u64 *)p)[1] = ~0ULL; }
        return 0;
    }
    case 99: { /* sysinfo */
        if (!uok(a0, 112)) return -E_FAULT;
        u64 *s = (u64 *)a0;
        memset(s, 0, 112);
        s[0] = uptime_ms() / 1000;
        s[4] = mm_total_pages() * 4096;
        s[5] = mm_free_pages() * 4096;
        ((u32 *)s)[26] = 1; /* mem_unit */
        return 0;
    }
    case 318: { /* getrandom */
        if (!uok(a0, a1)) return -E_FAULT;
        for (u64 i = 0; i < a1; i++) ((u8 *)a0)[i] = (u8)(tk_rand() >> 24);
        return (long)a1;
    }
    case 60: case 231: /* exit, exit_group */
        tk_exit_code = a0 & 0xFF;
        tk_exit_to_kernel();
        return 0;
    case 169: /* reboot */
        if (a2 == 0x4321FEDC) tk_poweroff(0);
        if (a2 == 0x01234567) tk_poweroff(1);
        return 0;
    case 59: { /* execve */
        static char sbuf[8192];
        static const char *av[64], *ev[32];
        int ac = 0, ec = 0, so = 0;
        if ((rc = copy_str(a0, path, sizeof path))) return rc;
        resolve(cwd, path, abs);
        const u8 *d; u64 n; int isdir;
        if (tar_lookup(abs, &d, &n, &isdir)) return -E_NOENT;
        if (isdir) return -13;
        for (int pass = 0; pass < 2; pass++) {
            u64 vec = pass ? a2 : a1;
            for (int i = 0; vec && i < 63; i++) {
                if (!uok(vec + i * 8, 8)) return -E_FAULT;
                u64 sp = ((u64 *)vec)[i];
                if (!sp) break;
                int l = copy_str(sp, sbuf + so, (int)sizeof sbuf - so);
                if (l) return -7; /* E2BIG */
                if (pass == 0 && ac < 63) av[ac++] = sbuf + so;
                else if (pass == 1 && ec < 31) ev[ec++] = sbuf + so;
                so += (int)strlen(sbuf + so) + 1;
            }
        }
        av[ac] = NULL; ev[ec] = NULL;
        if (!ac) { av[0] = abs; ac = 1; }
        u64 entry, sp;
        long e = elf_exec(abs, ac, av, a2 ? ev : NULL, &entry, &sp);
        if (e) {
            if (e != -2 && e != -8) { klog("execve: load failed (%d)\n", (int)e); tk_exit_code = 127; tk_exit_to_kernel(); }
            return e;
        }
        wrmsr(0xC0000100, 0);
        r->rcx = entry;
        r->user_rsp = sp;
        r->rdi = r->rsi = r->rdx = r->r10 = r->r8 = r->r9 = 0;
        return 0;
    }
    case 57: case 58: case 56: return -E_NOSYS; /* fork/vfork/clone: not yet */
    case 22: case 293: return -E_NOSYS; /* pipe */
    /* ---- TinyKuznixOS extensions ---- */
    case 1000: { /* fb_info(u32[2]) */
        if (!uok(a0, 8)) return -E_FAULT;
        gfx_info((u32 *)a0, (u32 *)a0 + 1);
        return 0;
    }
    case 1001: /* fb_blit(x, y, w, h, pixels) */
        if (!uok(a4, a2 * a3 * 4)) return -E_FAULT;
        gfx_blit((int)a0, (int)a1, (int)a2, (int)a3, (const u32 *)a4);
        return 0;
    case 1002: { input_poll(); return kbd_getc(); } /* non-blocking key read, -1 if none */
    case 1003: sleep_ms(0); gui_idle(); return 0;
    }
    return -E_NOSYS;
}

volatile int tk_in_syscall;
volatile u64 tk_cur_nr;
void tk_syscall_c(void *regs) {
    struct sysregs *r = regs;
    tk_cur_nr = r->rax;
    tk_in_syscall = 1;
    r->rax = (u64)tk_syscall_dispatch(r);
    tk_in_syscall = 0;
}
