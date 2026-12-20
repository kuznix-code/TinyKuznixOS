/* TinyKuznixOS - foreign syscall ABIs, part 1: ABI table, FreeBSD / OpenBSD / NetBSD / Darwin (BSD + Mach traps) and Zircon.
 *
 * A task's `abi` (set by execve from the image: ELF OSABI / notes, Mach-O, PE) decides how its `syscall` instruction is read.
 * The BSD-family ABIs share one implementation: the call number is mapped to a canonical operation with the generated tables in
 * abi_tables.h, arguments are translated (flags, signal numbers, clock ids, struct stat layouts ...) and the existing Linux
 * handler does the work; the result goes back the BSD way (positive errno in rax + carry flag in rflags).
 *
 * Not translated, by design: signal *delivery* to user handlers (sigaction is accepted and ignored: default actions still apply),
 * sockets, threads, directory reads (getdents formats differ), sysctl (always ENOENT).  See docs/ABI.md. */
#include "sys.h"
#include "abi.h"
#include "abi_tables.h"

s64 tk_syscall_dispatch(struct regs *r);
static int abi_trace; /* set non-zero to log unimplemented foreign syscalls; also used as a private sleep channel */
void tk_stat_file(struct file *f, u64 *st);

const char *const abi_name[ABI_COUNT] = {"linux", "freebsd", "openbsd", "netbsd", "darwin", "windows", "zircon"};

int abi_compiled(int abi) {
    switch (abi) {
    case ABI_LINUX: return 1;
    case ABI_FREEBSD: case ABI_OPENBSD: case ABI_NETBSD: return CONFIG_ABI_BSD;
    case ABI_DARWIN: return CONFIG_ABI_DARWIN;
    case ABI_WINDOWS: return CONFIG_ABI_WINDOWS;
    case ABI_ZIRCON: return CONFIG_ABI_ZIRCON;
    }
    return 0;
}

int abi_from_name(const char *s) {
    for (int i = 0; i < ABI_COUNT; i++)
        if (!strcmp(s, abi_name[i])) return i;
    if (!strcmp(s, "macos") || !strcmp(s, "xnu")) return ABI_DARWIN;
    if (!strcmp(s, "win") || !strcmp(s, "nt") || !strcmp(s, "win64")) return ABI_WINDOWS;
    if (!strcmp(s, "fuchsia")) return ABI_ZIRCON;
    return -1;
}

s64 abi_syscall(struct regs *r) {
    switch (current->abi) {
#if CONFIG_ABI_BSD
    case ABI_FREEBSD: case ABI_OPENBSD: case ABI_NETBSD: return bsd_syscall(r, current->abi);
#endif
#if CONFIG_ABI_DARWIN
    case ABI_DARWIN: return darwin_syscall(r);
#endif
#if CONFIG_ABI_WINDOWS
    case ABI_WINDOWS: return win_syscall(r);
#endif
#if CONFIG_ABI_ZIRCON
    case ABI_ZIRCON: return zx_syscall(r);
#endif
    }
    return -ENOSYS;
}

/* run a Linux syscall on the caller's own register frame (arguments already translated in place) */
static s64 lx(struct regs *r, int nr) {
    r->rax = (u64)nr;
    return tk_syscall_dispatch(r);
}

/* run a Linux syscall on a private copy of the frame (the caller keeps its registers) */
static s64 lxc(struct regs *r, int nr, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5) {
    struct regs c = *r;
    c.rdi = a0; c.rsi = a1; c.rdx = a2; c.r10 = a3; c.r8 = a4; c.r9 = a5;
    c.rax = (u64)nr;
    return tk_syscall_dispatch(&c);
}

#if CONFIG_ABI_BSD || CONFIG_ABI_DARWIN
/* ---------------------------------------------------------------- BSD family ---------------------------------------------------------------- */

static const u8 *const abi_ops[4] = {abi_fb_op, abi_ob_op, abi_nb_op, abi_xn_op};
static const u16 abi_nops[4] = {ABI_FB_NOPS, ABI_OB_NOPS, ABI_NB_NOPS, ABI_XN_NOPS};

/* Linux x86_64 number of each canonical operation (0 = needs a handler of its own) */
static const u16 lxnr[BOP_COUNT] = {
    [BOP_EXIT] = 231, [BOP_READ] = 0, [BOP_WRITE] = 1, [BOP_CLOSE] = 3, [BOP_WAIT4] = 61, [BOP_LINK] = 86, [BOP_UNLINK] = 87,
    [BOP_CHDIR] = 80, [BOP_FCHDIR] = 81, [BOP_CHMOD] = 90, [BOP_FCHMOD] = 91, [BOP_CHOWN] = 92, [BOP_LCHOWN] = 94,
    [BOP_GETPID] = 39, [BOP_GETPPID] = 110, [BOP_GETUID] = 102, [BOP_GETEUID] = 107, [BOP_GETGID] = 104, [BOP_GETEGID] = 108,
    [BOP_ACCESS] = 21, [BOP_SYNC] = 162, [BOP_DUP] = 32, [BOP_DUP2] = 33, [BOP_UMASK] = 95, [BOP_MKDIR] = 83, [BOP_RMDIR] = 84,
    [BOP_RENAME] = 82, [BOP_SYMLINK] = 88, [BOP_READLINK] = 89, [BOP_FSYNC] = 74, [BOP_READV] = 19, [BOP_WRITEV] = 20,
    [BOP_MUNMAP] = 11, [BOP_MPROTECT] = 10, [BOP_GETTIMEOFDAY] = 96, [BOP_NANOSLEEP] = 35, [BOP_SCHED_YIELD] = 24,
    [BOP_EXECVE] = 59, [BOP_SETSID] = 112, [BOP_POLL] = 7, [BOP_FORK] = 57, [BOP_MKDIRAT] = 258, [BOP_UNLINKAT] = 263,
    [BOP_READLINKAT] = 267,
};

static inline int ibsd(int abi) { return abi - ABI_FREEBSD; } /* ABI_FREEBSD..ABI_DARWIN -> 0..3 */

static u32 oflags_lx(const struct abi_consts *c, u64 f) {
    u32 o = (u32)(f & 3);
    if (c->o_nonblock && (f & c->o_nonblock)) o |= O_NONBLOCK;
    if (c->o_append && (f & c->o_append)) o |= O_APPEND;
    if (c->o_creat && (f & c->o_creat)) o |= O_CREAT;
    if (c->o_trunc && (f & c->o_trunc)) o |= O_TRUNC;
    if (c->o_excl && (f & c->o_excl)) o |= O_EXCL;
    if (c->o_nofollow && (f & c->o_nofollow)) o |= O_NOFOLLOW;
    if (c->o_directory && (f & c->o_directory)) o |= O_DIRECTORY;
    if (c->o_cloexec && (f & c->o_cloexec)) o |= O_CLOEXEC;
    if (c->o_noctty && (f & c->o_noctty)) o |= O_NOCTTY;
    return o;
}

static u64 oflags_from_lx(const struct abi_consts *c, u32 f) {
    u64 o = f & 3;
    if (f & O_NONBLOCK) o |= c->o_nonblock;
    if (f & O_APPEND) o |= c->o_append;
    if (f & O_CREAT) o |= c->o_creat;
    if (f & O_TRUNC) o |= c->o_trunc;
    if (f & O_EXCL) o |= c->o_excl;
    if (f & O_NOFOLLOW) o |= c->o_nofollow;
    if (f & O_DIRECTORY) o |= c->o_directory;
    if (f & O_CLOEXEC) o |= c->o_cloexec;
    return o;
}

static u64 dirfd_lx(const struct abi_consts *c, u64 fd) {
    return (s32)fd == (s32)c->at_fdcwd ? (u64)(s64)AT_FDCWD : fd;
}

static int clock_lx(int abi, const struct abi_consts *c, u64 id) {
    u32 v = (u32)id;
    if (v == (u32)c->clk_realtime) return 0;
    if (v == (u32)c->clk_monotonic) return 1;
    if (v == (u32)c->clk_process) return 2;
    if (v == (u32)c->clk_thread) return 3;
    if (abi == ABI_FREEBSD) { /* sys/time.h: UPTIME 5, UPTIME_PRECISE 7, UPTIME_FAST 8, MONOTONIC_PRECISE 11, _FAST 12; REALTIME_PRECISE 9, _FAST 10, SECOND 13 */
        if (v == 5 || v == 7 || v == 8 || v == 11 || v == 12) return 1;
        if (v == 9 || v == 10 || v == 13) return 0;
    }
    if (abi == ABI_OPENBSD && v == 6) return 7; /* CLOCK_BOOTTIME */
    return -1;
}

/* BSD result convention: error = positive errno in rax with the carry flag set, success clears carry */
static s64 bsd_ret(struct regs *r, int bi, s64 rc) {
    if (rc == -ERESTARTSYS) rc = -EINTR; /* the arguments were translated in place: a transparent restart would replay them wrongly */
    if (rc < 0 && rc > -4096) {
        int e = (int)-rc;
        r->r11 |= 1;
        return e < 134 ? abi_errno[bi][e] : 22;
    }
    r->r11 &= ~1ULL;
    return rc;
}

/* ---- struct stat conversion: Linux x86_64 layout (st[18]) -> each ABI's layout ---- */
struct tspec { s64 sec, nsec; };
static void put32(u8 *b, int o, u32 v) { memcpy(b + o, &v, 4); }
static void put64(u8 *b, int o, u64 v) { memcpy(b + o, &v, 8); }
static void putts(u8 *b, int o, s64 sec) { put64(b, o, (u64)sec); put64(b, o + 8, 0); }

static int stat_out(int abi, const u64 *st, u64 ubuf) {
    u8 b[224];
    memset(b, 0, sizeof b);
    u64 dev = st[0], ino = st[1], nlink = st[2], rdev = st[5], size = st[6], blksz = st[7], blocks = st[8];
    u32 mode = ((const u32 *)st)[6], uid = ((const u32 *)st)[7], gid = ((const u32 *)st)[8];
    s64 at = (s64)st[9], mt = (s64)st[11], ct = (s64)st[13];
    int n = 0;
    switch (abi) {
    case ABI_FREEBSD: /* sys/sys/stat.h, FreeBSD 12+: 224 bytes */
        put64(b, 0, dev); put64(b, 8, ino); put64(b, 16, nlink); put32(b, 24, mode & 0xffff); put32(b, 28, uid); put32(b, 32, gid);
        put64(b, 40, rdev); putts(b, 48, at); putts(b, 64, mt); putts(b, 80, ct); putts(b, 96, ct);
        put64(b, 112, size); put64(b, 120, blocks); put32(b, 128, (u32)blksz);
        n = 224;
        break;
    case ABI_OPENBSD: /* 128 bytes: mode dev ino nlink uid gid rdev atim mtim ctim size blocks blksize flags gen birthtim */
        put32(b, 0, mode); put32(b, 4, (u32)dev); put64(b, 8, ino); put32(b, 16, (u32)nlink); put32(b, 20, uid); put32(b, 24, gid);
        put32(b, 28, (u32)rdev); putts(b, 32, at); putts(b, 48, mt); putts(b, 64, ct); put64(b, 80, size); put64(b, 88, blocks);
        put32(b, 96, (u32)blksz); putts(b, 112, ct);
        n = 128;
        break;
    case ABI_NETBSD: /* 152 bytes: dev mode ino nlink uid gid rdev atim mtim ctim birthtim size blocks blksize flags gen spare[2] */
        put64(b, 0, dev); put32(b, 8, mode); put64(b, 16, ino); put32(b, 24, (u32)nlink); put32(b, 28, uid); put32(b, 32, gid);
        put64(b, 40, rdev); putts(b, 48, at); putts(b, 64, mt); putts(b, 80, ct); putts(b, 96, ct);
        put64(b, 112, size); put64(b, 120, blocks); put32(b, 128, (u32)blksz);
        n = 152;
        break;
    default: /* Darwin struct stat64, 144 bytes */
        put32(b, 0, (u32)dev); { u16 m = (u16)mode, l = (u16)nlink; memcpy(b + 4, &m, 2); memcpy(b + 6, &l, 2); }
        put64(b, 8, ino); put32(b, 16, uid); put32(b, 20, gid); put32(b, 24, (u32)rdev);
        putts(b, 32, at); putts(b, 48, mt); putts(b, 64, ct); putts(b, 80, ct);
        put64(b, 96, size); put64(b, 104, blocks); put32(b, 112, (u32)blksz);
        n = 144;
        break;
    }
    return copy_to_user(ubuf, b, (u64)n);
}

static s64 bsd_stat(int abi, int op, struct regs *r, const struct abi_consts *c) {
    u64 st[18];
    struct inode *i = NULL;
    u64 ubuf;
    if (op == BOP_FSTAT) {
        struct file *f = fd_get((int)A0);
        if (!f) return -EBADF;
        tk_stat_file(f, st);
        ubuf = A1;
    } else {
        int dirfd = AT_FDCWD, flags = 0;
        u64 upath = A0;
        ubuf = A1;
        if (op == BOP_FSTATAT) {
            dirfd = (int)dirfd_lx(c, A0); upath = A1; ubuf = A2;
            if (A3 & c->at_symlink_nofollow) flags |= AT_SYMLINK_NOFOLLOW;
        } else if (op == BOP_LSTAT) flags |= AT_SYMLINK_NOFOLLOW;
        int rc = resolve_at(dirfd, upath, flags, &i);
        if (rc) return rc;
        vfs_stat(i, st);
        iput(i);
    }
    return stat_out(abi, st, ubuf);
}

static s64 bsd_ioctl(int abi, struct regs *r) {
    u32 req = (u32)A1;
    u32 termios_get = abi == ABI_DARWIN ? 0x40487413u : 0x402c7413u; /* TIOCGETA = _IOR('t', 19, struct termios) */
    switch (req) {
    case 0x40087468u: A1 = 0x5413; return lx(r, 16); /* TIOCGWINSZ: struct winsize is {u16 row, col, xpixel, ypixel} everywhere */
    case 0x80087467u: A1 = 0x5414; return lx(r, 16); /* TIOCSWINSZ */
    case 0x4004667fu: A1 = 0x541B; return lx(r, 16); /* FIONREAD */
    case 0x8004667eu: A1 = 0x5421; return lx(r, 16); /* FIONBIO */
    default: break;
    }
    if (req == termios_get) { /* isatty(): ask Linux TCGETS into scratch space below the stack, hand back a mostly-zero termios */
        u64 tmp = r->rsp - 512, dst = A2;
        s64 rc = lxc(r, 16, A0, 0x5401, tmp, 0, 0, 0);
        if (rc < 0) return rc;
        u8 t[72];
        memset(t, 0, sizeof t);
        u8 lxt[36];
        if (copy_from_user(lxt, tmp, 36)) return -EFAULT;
        memcpy(t, lxt, 16); /* c_iflag c_oflag c_cflag c_lflag are the first four 32-bit words on Linux; Darwin widens them below */
        if (abi == ABI_DARWIN) { u32 *w = (u32 *)lxt; u64 q[4] = {w[0], w[1], w[2], w[3]}; memcpy(t, q, 32); t[32 + 16] = 1; }
        else t[16 + 16] = 1; /* VMIN */
        return copy_to_user(dst, t, abi == ABI_DARWIN ? 72 : 44);
    }
    /* TIOCSETA / TIOCSETAW / TIOCSETAF: accept (the console is always cooked-compatible) */
    if ((req & 0xffff) == 0x7414 || (req & 0xffff) == 0x7415 || (req & 0xffff) == 0x7416) return 0;
    return -ENOTTY;
}

static s64 bsd_fcntl(const struct abi_consts *c, struct regs *r) {
    u64 cmd = A1;
    if (c->f_dupfd_cloexec != 0xffffffffULL && cmd == c->f_dupfd_cloexec) cmd = 1030;
    if (cmd == 3) { s64 rc = lx(r, 72); return rc < 0 ? rc : (s64)oflags_from_lx(c, (u32)rc); }
    if (cmd == 4) A2 = oflags_lx(c, A2) & ~3u;
    else if (cmd > 4 && cmd != 1030) return -EINVAL;
    A1 = cmd;
    return lx(r, 72);
}

static s64 bsd_getrlimit(int abi, const struct abi_consts *c, struct regs *r) {
    (void)abi;
    u64 res = A0, ubuf = A1;
    if (res >= 16 || c->rlim[res] == 0xff) return -EINVAL;
    s64 rc = lxc(r, 97, c->rlim[res], ubuf, 0, 0, 0, 0);
    if (rc < 0) return rc;
    u64 v[2];
    if (copy_from_user(v, ubuf, 16)) return -EFAULT;
    for (int i = 0; i < 2; i++)
        if (v[i] == ~0ULL) v[i] = c->rlim_inf;
    return copy_to_user(ubuf, v, 16);
}

static s64 bsd_mmap(int abi, const struct abi_consts *c, struct regs *r) {
    u64 fl = A3, pos = A5, lf = 0;
    if (abi == ABI_NETBSD) { /* mmap(addr, len, prot, flags, fd, PAD, off): the offset is the 7th argument, on the stack */
        if (copy_from_user(&pos, r->rsp + 8, 8)) return -EFAULT;
    }
    if (fl & c->map_shared) lf |= MAP_SHARED;
    if (fl & c->map_private) lf |= MAP_PRIVATE;
    if (fl & c->map_fixed) lf |= MAP_FIXED;
    if (fl & c->map_anon) lf |= MAP_ANON;
    A3 = lf; A5 = pos;
    return lx(r, 9);
}

static s64 bsd_op(struct regs *r, int abi, int op) {
    const struct abi_consts *c = &abi_consts[ibsd(abi)];
    switch (op) {
    case BOP_FORK: { /* child sees rdx = 1 (and a clear carry flag) */
        r->r11 &= ~1ULL;
        r->rdx = 1;
        s64 rc = lx(r, 57);
        r->rdx = 0;
        return rc;
    }
    case BOP_GETPID: { s64 rc = lx(r, 39); if (abi == ABI_NETBSD) r->rdx = (u64)current->ppid; return rc; }
    case BOP_GETUID: case BOP_GETGID: {
        s64 rc = lx(r, lxnr[op]);
        if (abi == ABI_NETBSD) r->rdx = (u64)rc; /* getuid_with_euid / getgid_with_egid return the effective id in rdx */
        return rc;
    }
    case BOP_OPEN: A1 = oflags_lx(c, A1); return lx(r, 2);
    case BOP_OPENAT: A0 = dirfd_lx(c, A0); A2 = oflags_lx(c, A2); return lx(r, 257);
    case BOP_FACCESSAT: A0 = dirfd_lx(c, A0); A3 = 0; return lx(r, 269);
    case BOP_MKDIRAT: case BOP_READLINKAT: A0 = dirfd_lx(c, A0); return lx(r, lxnr[op]);
    case BOP_UNLINKAT: A0 = dirfd_lx(c, A0); A2 = (A2 & c->at_removedir) ? AT_REMOVEDIR : 0; return lx(r, 263);
    case BOP_KILL: {
        u64 s = A1;
        if (s > 33 || (s && !abi_sig[ibsd(abi)][s])) return -EINVAL;
        A1 = s ? abi_sig[ibsd(abi)][s] : 0;
        return lx(r, 62);
    }
    case BOP_WAIT4: A3 = 0; return lx(r, 61); /* struct rusage layouts differ: not returned */
    case BOP_PIPE:
        if (abi == ABI_OPENBSD) { A1 = 0; return lx(r, 293); } /* pipe(int fds[2]) */
        { /* register-return pipe (NetBSD, Darwin): fds in rax/rdx */
            u64 tmp = r->rsp - 256;
            s64 rc = lxc(r, 22, tmp, 0, 0, 0, 0, 0);
            if (rc < 0) return rc;
            int fds[2];
            if (copy_from_user(fds, tmp, 8)) return -EFAULT;
            r->rdx = (u64)fds[1];
            return fds[0];
        }
    case BOP_PIPE2: A1 = oflags_lx(c, A1); return lx(r, 293);
    case BOP_MMAP: return bsd_mmap(abi, c, r);
    case BOP_MADVISE: return 0;
    case BOP_LSEEK:
        if (abi == ABI_NETBSD) { A1 = A2; A2 = A3; } /* lseek(fd, PAD, off, whence) */
        return lx(r, 8);
    case BOP_PREAD: case BOP_PWRITE:
        if (abi == ABI_NETBSD) A3 = A4; /* (fd, buf, n, PAD, off): the offset is the 5th argument */
        return lx(r, op == BOP_PREAD ? 17 : 18);
    case BOP_TRUNCATE: case BOP_FTRUNCATE:
        if (abi == ABI_NETBSD) A1 = A2; /* (x, PAD, length) */
        return lx(r, op == BOP_TRUNCATE ? 76 : 77);
    case BOP_IOCTL: return bsd_ioctl(abi, r);
    case BOP_FCNTL: return bsd_fcntl(c, r);
    case BOP_CLOCK_GETTIME: case BOP_CLOCK_GETRES: {
        int id = clock_lx(abi, c, A0);
        if (id < 0) return -EINVAL;
        A0 = (u64)id;
        return lx(r, op == BOP_CLOCK_GETTIME ? 228 : 229);
    }
    case BOP_GETRLIMIT: return bsd_getrlimit(abi, c, r);
    case BOP_GETCWD: { s64 rc = lx(r, 79); return rc < 0 ? rc : 0; }
    case BOP_GETRANDOM: return lx(r, 318);
    case BOP_GETENTROPY: { A2 = 0; s64 rc = lx(r, 318); return rc < 0 ? rc : 0; }
    case BOP_ISSETUGID: return 0;
    case BOP_SYSCTL: return -ENOENT;
    case BOP_SIGPROCMASK: {
        u64 oset = abi == ABI_OPENBSD ? 0 : A2;
        if (oset) { u32 z = 0; if (copy_to_user(oset, &z, 4)) return -EFAULT; }
        return 0; /* OpenBSD returns the old mask by value: 0 */
    }
    case BOP_SIGACTION: {
        if (A2) { u8 z[16] = {0}; if (copy_to_user(A2, z, 16)) return -EFAULT; }
        return 0; /* handlers are never installed: see the file header */
    }
    case BOP_STAT: case BOP_LSTAT: case BOP_FSTAT: case BOP_FSTATAT: return bsd_stat(abi, op, r, c);
    case BOP_THREAD_SELFID: return current->tid;
    default: break;
    }
    if (op < BOP_COUNT && lxnr[op] != 0) return lx(r, lxnr[op]);
    if (op == BOP_READ) return lx(r, 0);
    return -ENOSYS;
}

s64 bsd_syscall(struct regs *r, int abi) {
    int bi = ibsd(abi);
    u64 nr = r->rax;
    int op = BOP_NONE;
    if (abi == ABI_DARWIN) nr &= 0xffffff; /* class bits already checked by darwin_syscall */
    if (nr < abi_nops[bi]) op = abi_ops[bi][nr];
    if (op == BOP_NONE) { if (abi_trace) kprintf("abi: %s syscall %llu not implemented\n", abi_name[abi], nr); return bsd_ret(r, bi, -ENOSYS); }
    return bsd_ret(r, bi, bsd_op(r, abi, op));
}
#endif /* BSD or Darwin */

#if CONFIG_ABI_DARWIN
/* ---------------------------------------------------------------- Darwin ---------------------------------------------------------------- */
/* rax = class << 24 | number: 1 = Mach trap, 2 = BSD, 3 = machdep.  Mach traps return kern_return_t in rax (no carry convention). */
s64 darwin_syscall(struct regs *r) {
    u32 cls = (u32)(r->rax >> 24) & 0xf, nr = (u32)r->rax & 0xffffff;
    if (cls == 2) return bsd_syscall(r, ABI_DARWIN);
    if (cls == 3) { r->r11 &= ~1ULL; return 0; } /* machdep (thread_fast_set_cthread_self ...): accepted, %gs TLS is not supported */
    if (cls != 1) return -ENOSYS;
    s64 rc = 0; /* KERN_SUCCESS */
    switch (nr) {
    case MT_KERNELRPC_MACH_VM_ALLOCATE_TRAP: { /* (target, mach_vm_address_t *addr, size, flags): flags & 1 = VM_FLAGS_ANYWHERE */
        u64 addr = 0, size = A2;
        if (copy_from_user(&addr, A1, 8)) { rc = 1; break; }
        s64 m = lxc(r, 9, (A3 & 1) ? 0 : addr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | ((A3 & 1) ? 0 : MAP_FIXED), (u64)-1, 0);
        if (m < 0 && m > -4096) { rc = 3; break; } /* KERN_NO_SPACE */
        if (copy_to_user(A1, &m, 8)) rc = 1;
        break;
    }
    case MT_KERNELRPC_MACH_VM_DEALLOCATE_TRAP: rc = lxc(r, 11, A1, A2, 0, 0, 0, 0) ? 1 : 0; break;
    case MT_KERNELRPC_MACH_VM_PROTECT_TRAP: rc = lxc(r, 10, A1, A2, A4, 0, 0, 0) ? 2 : 0; break; /* (target, addr, size, set_max, prot) */
    case MT_MACH_REPLY_PORT: rc = 0x403; break;
    case MT_THREAD_SELF_TRAP: rc = 0x203; break;
    case MT_TASK_SELF_TRAP: rc = 0x103; break;
    case MT_HOST_SELF_TRAP: rc = 0x303; break;
    case MT_MACH_TIMEBASE_INFO_TRAP: { u32 tb[2] = {1, 1}; rc = copy_to_user(A0, tb, 8) ? 1 : 0; break; } /* absolute time unit = 1 ns */
    case MT_MACH_WAIT_UNTIL_TRAP: sleep_timeout(&abi_trace, 1); break;
    case MT_SWTCH_PRI: case MT_SWTCH: case MT_THREAD_SWITCH: schedule(); break;
    case MT_MACH_MSG_TRAP: rc = 0x10000003; break; /* MACH_SEND_INVALID_DEST: no Mach IPC */
    default:
        if (abi_trace) kprintf("abi: darwin mach trap %u not implemented\n", nr);
        rc = 5; /* KERN_FAILURE */
    }
    return rc;
}
#endif /* CONFIG_ABI_DARWIN */

#if CONFIG_ABI_ZIRCON
/* ---------------------------------------------------------------- Zircon ---------------------------------------------------------------- */
/* zircon/errors.h */
#define ZX_OK 0
#define ZX_ERR_NOT_SUPPORTED (-2)
#define ZX_ERR_NO_MEMORY (-4)
#define ZX_ERR_INVALID_ARGS (-10)
#define ZX_ERR_BAD_SYSCALL (-13)
#define ZX_ERR_OUT_OF_RANGE (-14)
#define ZX_ERR_BAD_STATE (-20)
#define ZX_ERR_TIMED_OUT (-21)
#define ZX_ERR_ACCESS_DENIED (-30)
#define ZX_VM_PERM_READ 1
#define ZX_VM_PERM_WRITE 2
#define ZX_VM_PERM_EXECUTE 4
#define ZX_HANDLE_VMO_TAG 5 /* a VMO handle is (pages << 4) | 5: there is no handle table, a VMO is just a size */

static u32 zx_prot(u64 o) {
    return ((o & ZX_VM_PERM_READ) ? PROT_READ : 0) | ((o & ZX_VM_PERM_WRITE) ? PROT_WRITE : 0) | ((o & ZX_VM_PERM_EXECUTE) ? PROT_EXEC : 0);
}

s64 zx_syscall(struct regs *r) {
    u64 nr = r->rax;
    switch (nr) {
    case TKZX_process_exit: do_exit_group((int)A0); /* noreturn */
    case TKZX_thread_exit: do_exit_group(0);
    case TKZX_debug_write: {
        u64 buf = A0, n = A1;
        char k[256];
        while (n) {
            u64 c = n > sizeof k ? sizeof k : n;
            if (copy_from_user(k, buf, c)) return ZX_ERR_INVALID_ARGS;
            tty_write(k, c);
            buf += c; n -= c;
        }
        return ZX_OK;
    }
    case TKZX_debug_read: { /* (handle, buf, len, *actual): whatever the console has right now */
        u64 got = 0;
        while (got < A2) {
            int ch = tty_getc_nb();
            if (ch < 0) break;
            u8 b = (u8)ch;
            if (copy_to_user(A1 + got, &b, 1)) return ZX_ERR_INVALID_ARGS;
            got++;
        }
        if (A3 && put_user_u64(A3, got)) return ZX_ERR_INVALID_ARGS;
        return ZX_OK;
    }
    case TKZX_clock_get_monotonic: return (s64)(uptime_us() * 1000);
    case TKZX_clock_get: { /* (clock_id: 0 monotonic, 1 UTC, 2 thread, *out_ns) */
        u64 ns = A0 == 1 ? realtime_us() * 1000 : uptime_us() * 1000;
        if (A0 > 2) return ZX_ERR_INVALID_ARGS;
        return put_user_u64(A1, ns) ? ZX_ERR_INVALID_ARGS : ZX_OK;
    }
    case TKZX_nanosleep: { /* absolute monotonic deadline in ns */
        for (;;) {
            u64 now = uptime_us() * 1000;
            if (now >= A0) return ZX_OK;
            u64 ms = (A0 - now + 999999) / 1000000;
            if (sleep_timeout(&abi_trace, ms > 1000 ? 1000 : ms) == 0 && signal_pending(current)) return ZX_OK;
        }
    }
    case TKZX_ticks_get: return (s64)(uptime_us() * 1000);
    case TKZX_ticks_per_second: return 1000000000;
    case TKZX_cprng_draw: {
        u64 buf = A0, n = A1;
        if (n > 256) return ZX_ERR_OUT_OF_RANGE;
        u8 k[256];
        for (u64 i = 0; i < n; i += 8) { u64 v = tk_rand(); memcpy(k + i, &v, n - i < 8 ? n - i : 8); }
        return copy_to_user(buf, k, n) ? ZX_ERR_INVALID_ARGS : ZX_OK;
    }
    case TKZX_handle_close: return ZX_OK;
    case TKZX_handle_duplicate: return put_user_u32(A2, (u32)A0) ? ZX_ERR_INVALID_ARGS : ZX_OK;
    case TKZX_vmo_create: { /* (size, options, *out) */
        u64 pages = (A0 + PAGE - 1) / PAGE;
        if (!pages || pages > (1ULL << 24)) return ZX_ERR_OUT_OF_RANGE;
        return put_user_u32(A2, (u32)((pages << 4) | ZX_HANDLE_VMO_TAG)) ? ZX_ERR_INVALID_ARGS : ZX_OK;
    }
    case TKZX_vmo_get_size: {
        if ((A0 & 0xf) != ZX_HANDLE_VMO_TAG) return ZX_ERR_BAD_STATE;
        return put_user_u64(A1, (A0 >> 4) * PAGE) ? ZX_ERR_INVALID_ARGS : ZX_OK;
    }
    case TKZX_vmar_map: { /* (vmar, options, vmar_offset, vmo, vmo_offset, len, *mapped_addr): fresh zero-filled memory each time */
        if ((A3 & 0xf) != ZX_HANDLE_VMO_TAG) return ZX_ERR_BAD_STATE;
        u32 prot = zx_prot(A1);
        if (!prot) prot = PROT_READ;
        s64 m = lxc(r, 9, 0, A5, prot, MAP_PRIVATE | MAP_ANON, (u64)-1, 0);
        if (m < 0 && m > -4096) return ZX_ERR_NO_MEMORY;
        return put_user_u64(r->r12, (u64)m) ? ZX_ERR_INVALID_ARGS : ZX_OK;
    }
    case TKZX_vmar_unmap: return lxc(r, 11, A1, A2, 0, 0, 0, 0) ? ZX_ERR_INVALID_ARGS : ZX_OK; /* (vmar, addr, len) */
    case TKZX_vmar_protect: return lxc(r, 10, A2, A3, zx_prot(A1), 0, 0, 0) ? ZX_ERR_ACCESS_DENIED : ZX_OK; /* (vmar, options, addr, len) */
    case TKZX_futex_wait: { /* (value_ptr, current_value, new_futex_owner, deadline) */
        s64 rc = lxc(r, 202, A0, 0x80 /* FUTEX_WAIT | PRIVATE */, A1, 0, 0, 0);
        if (rc == -EAGAIN) return ZX_ERR_BAD_STATE;
        return rc < 0 ? ZX_ERR_INVALID_ARGS : ZX_OK;
    }
    case TKZX_futex_wake: return lxc(r, 202, A0, 0x81 /* FUTEX_WAKE | PRIVATE */, A1, 0, 0, 0) < 0 ? ZX_ERR_INVALID_ARGS : ZX_OK;
    case TKZX_system_get_num_cpus: return 1;
    }
    if (abi_trace) kprintf("abi: zircon syscall %llu not implemented\n", nr);
    return ZX_ERR_BAD_SYSCALL;
}
#endif /* CONFIG_ABI_ZIRCON */
