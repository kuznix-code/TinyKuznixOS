/* TinyKuznixOS - filesystem-related Linux syscalls */
#include "sys.h"
#include "../net/net.h"

#define O_LARGEFILE_FLAG 0100000
#define PIPE_SZ_REPORT 65536

struct inode *cwd_inode(void) { return current->fs->cwd; }

s64 get_path(u64 up, char *kp) {
    s64 n = strncpy_from_user(kp, up, PATH_MAX);
    if (n < 0) return n;
    if (n == 0) return -ENOENT;
    return 0;
}

/* resolve (dirfd, path) to an inode (+1 ref). flags: AT_SYMLINK_NOFOLLOW, AT_EMPTY_PATH */
int resolve_at(int dirfd, u64 upath, int flags, struct inode **out) {
    char p[PATH_MAX];
    s64 n = strncpy_from_user(p, upath, PATH_MAX);
    if (n < 0) return (int)n;
    struct inode *base = cwd_inode();
    if (n == 0) {
        if (!(flags & AT_EMPTY_PATH)) return -ENOENT;
        if (dirfd == AT_FDCWD) { *out = iget(base); return 0; }
        struct file *f = fd_get(dirfd);
        if (!f || !f->ino) return -EBADF;
        *out = iget(f->ino);
        return 0;
    }
    if (p[0] != '/' && dirfd != AT_FDCWD) {
        struct file *f = fd_get(dirfd);
        if (!f || !f->ino) return -EBADF;
        if ((f->ino->mode & S_IFMT) != S_IFDIR) return -ENOTDIR;
        base = f->ino;
    }
    return vfs_lookup(base, p, !(flags & AT_SYMLINK_NOFOLLOW), out);
}

static int parent_at(int dirfd, u64 upath, struct inode **dir, char *name) {
    char p[PATH_MAX];
    s64 n = strncpy_from_user(p, upath, PATH_MAX);
    if (n < 0) return (int)n;
    if (n == 0) return -ENOENT;
    struct inode *base = cwd_inode();
    if (p[0] != '/' && dirfd != AT_FDCWD) {
        struct file *f = fd_get(dirfd);
        if (!f || !f->ino) return -EBADF;
        base = f->ino;
    }
    return vfs_lookup_parent(base, p, dir, name);
}

static int is_dir(struct inode *i) { return (i->mode & S_IFMT) == S_IFDIR; }
static int proc_inode(struct inode *i) { return i->kind == IK_PROC || i->kind == IK_PROCDIR; }

/* ---------------- open ---------------- */
static s64 do_openat(int dirfd, u64 upath, u64 flags, u64 mode) {
    struct inode *ino = NULL;
    int acc = (int)(flags & O_ACCMODE);
    char p[PATH_MAX];
    s64 n = strncpy_from_user(p, upath, PATH_MAX);
    if (n < 0) return n;
    if (n == 0) return -ENOENT;
    struct inode *base = cwd_inode();
    if (p[0] != '/' && dirfd != AT_FDCWD) {
        struct file *df = fd_get(dirfd);
        if (!df || !df->ino) return -EBADF;
        base = df->ino;
    }
    int r = vfs_lookup(base, p, !(flags & O_NOFOLLOW), &ino);
    if (r == -ENOENT && (flags & O_CREAT)) {
        struct inode *dir;
        char name[256];
        r = vfs_lookup_parent(base, p, &dir, name);
        if (r) return r;
        if (!name[0] || proc_inode(dir)) { iput(dir); return -EACCES; }
        ino = vfs_new_inode(S_IFREG | ((u32)mode & ~current->fs->umask & 07777));
        if (!ino) { iput(dir); return -ENOMEM; }
        ino->uid = current->euid;
        ino->gid = current->egid;
        r = vfs_link_child(dir, name, ino);
        iput(dir);
        if (r) { iput(ino); return r; }
    } else if (r) {
        return r;
    } else if ((flags & O_CREAT) && (flags & O_EXCL)) {
        iput(ino);
        return -EEXIST;
    }
    u32 fmt = ino->mode & S_IFMT;
    if (fmt == S_IFLNK && !(flags & O_PATH)) { iput(ino); return -ELOOP; }
    if ((flags & O_DIRECTORY) && fmt != S_IFDIR) { iput(ino); return -ENOTDIR; }
    if (fmt == S_IFDIR && (acc != O_RDONLY || (flags & O_TRUNC))) { iput(ino); return -EISDIR; }
    if (proc_inode(ino) && acc != O_RDONLY) { iput(ino); return -EACCES; }
    struct file *f = NULL;
    if (ino->kind == IK_DEVTTY) {
        f = file_new(FT_TTY, (u32)flags & ~(O_CREAT | O_EXCL | O_TRUNC | O_NOCTTY | O_CLOEXEC));
    } else if (fmt == S_IFIFO) {
        if (!ino->pipe) {
            ino->pipe = pipe_new();
            if (!ino->pipe) { iput(ino); return -ENOMEM; }
        }
        int rd = acc != O_WRONLY, wr = acc != O_RDONLY;
        if (rd && wr) { iput(ino); return -EINVAL; } /* O_RDWR on a FIFO is unspecified; keep it simple */
        f = file_new(wr ? FT_PIPE_W : FT_PIPE_R, (u32)flags & ~(O_CREAT | O_EXCL | O_TRUNC | O_CLOEXEC));
        if (f) {
            f->pipe = ino->pipe;
            if (wr) f->pipe->writers++;
            else f->pipe->readers++;
        }
    } else {
        f = file_new(FT_INODE, (u32)flags & ~(O_CREAT | O_EXCL | O_TRUNC | O_NOCTTY | O_CLOEXEC));
        if (f && proc_inode(ino) && fmt == S_IFREG) {
            procfs_gen(ino, &f->buf, &f->blen);
        } else if (f && fmt == S_IFREG && (flags & O_TRUNC) && acc != O_RDONLY) {
            ino_truncate(ino, 0);
        }
    }
    if (!f) { iput(ino); return -ENOMEM; }
    f->ino = ino; /* the file owns the lookup reference */
    if (ino->kind == IK_DEVEVENT) evdev_open();
    int fd = fd_install(f, 0, (flags & O_CLOEXEC) != 0);
    if (fd < 0) { file_put(f); return fd; }
    return fd;
}

/* ---------------- stat ---------------- */
static void stat_synth(struct file *f, u64 *st) {
    memset(st, 0, 144);
    u32 mode = S_IFIFO | 0600;
    if (f->type == FT_SOCK || f->type == FT_NET) mode = S_IFSOCK | 0777;
    else if (f->type == FT_TTY) mode = S_IFCHR | 0620;
    st[0] = 1;
    st[1] = 1000 + (u64)(f->type);
    st[2] = 1;
    ((u32 *)st)[6] = mode;
    st[7] = 4096;
    st[9] = st[11] = st[13] = realtime_sec();
}

/* Linux x86_64 struct stat (144 bytes) of an open file into a kernel buffer; also used by the foreign-ABI layer (abi.c) */
void tk_stat_file(struct file *f, u64 *st) {
    if (f->ino) vfs_stat(f->ino, st);
    else stat_synth(f, st);
    if (f->ino && f->ino->kind == IK_DEVTTY) ((u32 *)st)[6] = S_IFCHR | 0620;
}

static s64 fstat_file(struct file *f, u64 ubuf) {
    u64 st[18];
    tk_stat_file(f, st);
    return copy_to_user(ubuf, st, 144);
}

static s64 stat_ino(struct inode *i, u64 ubuf) {
    u64 st[18];
    vfs_stat(i, st);
    return copy_to_user(ubuf, st, 144);
}

static s64 do_statx(int dirfd, u64 upath, int flags, u64 mask, u64 ubuf) {
    (void)mask;
    struct inode *i;
    int r = resolve_at(dirfd, upath, flags | ((flags & AT_EMPTY_PATH) ? 0 : 0), &i);
    if (r) return r;
    u8 sx[256];
    memset(sx, 0, sizeof sx);
    *(u32 *)(sx + 0) = 0x7ff;
    *(u32 *)(sx + 4) = 4096;
    *(u32 *)(sx + 16) = i->nlink;
    *(u32 *)(sx + 20) = i->uid;
    *(u32 *)(sx + 24) = i->gid;
    *(u16 *)(sx + 28) = (u16)i->mode;
    *(u64 *)(sx + 32) = i->ino;
    *(u64 *)(sx + 40) = i->size;
    *(u64 *)(sx + 48) = (i->size + 511) / 512;
    *(s64 *)(sx + 64) = i->atime;
    *(s64 *)(sx + 80) = i->ctime;
    *(s64 *)(sx + 96) = i->ctime;
    *(s64 *)(sx + 112) = i->mtime;
    *(u32 *)(sx + 128) = (i->rdev >> 8) & 0xfff;
    *(u32 *)(sx + 132) = i->rdev & 0xff;
    *(u32 *)(sx + 136) = 0;
    *(u32 *)(sx + 140) = 1;
    iput(i);
    return copy_to_user(ubuf, sx, sizeof sx);
}

/* ---------------- directories ---------------- */
static s64 do_getdents64(struct file *f, u64 ubuf, u64 cnt) {
    if (!f->ino || !is_dir(f->ino)) return -ENOTDIR;
    if (!uaccess_ok(ubuf, cnt, 1)) return -EFAULT;
    u64 off = 0;
    for (;;) {
        char name[256];
        u64 ino = 0;
        int type = 8;
        if (vfs_readdir(f->ino, f->dpos, name, &ino, &type)) break;
        u64 nl = strlen(name) + 1;
        u64 rl = (19 + nl + 7) & ~7ULL;
        if (off + rl > cnt) {
            if (!off) return -EINVAL;
            break;
        }
        u8 *e = (u8 *)(ubuf + off);
        memset(e, 0, rl);
        *(u64 *)e = ino ? ino : f->dpos + 1;
        *(u64 *)(e + 8) = f->dpos + 1;
        *(u16 *)(e + 16) = (u16)rl;
        e[18] = (u8)type;
        memcpy(e + 19, name, nl);
        off += rl;
        f->dpos++;
    }
    return (s64)off;
}

/* legacy getdents (78): struct linux_dirent {u64 ino; u64 off; u16 reclen; char name[]; ...; char type} */
static s64 do_getdents_old(struct file *f, u64 ubuf, u64 cnt) {
    if (!f->ino || !is_dir(f->ino)) return -ENOTDIR;
    if (!uaccess_ok(ubuf, cnt, 1)) return -EFAULT;
    u64 off = 0;
    for (;;) {
        char name[256];
        u64 ino = 0;
        int type = 8;
        if (vfs_readdir(f->ino, f->dpos, name, &ino, &type)) break;
        u64 nl = strlen(name) + 1;
        u64 rl = (18 + nl + 1 + 7) & ~7ULL;
        if (off + rl > cnt) {
            if (!off) return -EINVAL;
            break;
        }
        u8 *e = (u8 *)(ubuf + off);
        memset(e, 0, rl);
        *(u64 *)e = ino ? ino : f->dpos + 1;
        *(u64 *)(e + 8) = f->dpos + 1;
        *(u16 *)(e + 16) = (u16)rl;
        memcpy(e + 18, name, nl);
        e[rl - 1] = (u8)type;
        off += rl;
        f->dpos++;
    }
    return (s64)off;
}

static int dir_empty(struct inode *d) { return d->kids == NULL; }

static int is_ancestor(struct inode *anc, struct inode *i) {
    for (int k = 0; i && k < 64; k++) {
        if (i == anc) return 1;
        if (i == vfs_root()) break;
        i = i->parent;
    }
    return 0;
}

static s64 do_unlinkat(int dirfd, u64 upath, int flags) {
    struct inode *dir;
    char name[256];
    int r = parent_at(dirfd, upath, &dir, name);
    if (r) return r;
    s64 rc;
    struct inode *t = vfs_find_child(dir, name);
    if (proc_inode(dir)) rc = -EACCES;
    else if (!name[0] || !strcmp(name, ".") || !strcmp(name, "..")) rc = -EINVAL;
    else if (!t) rc = -ENOENT;
    else if (is_dir(t) && !(flags & AT_REMOVEDIR)) rc = -EISDIR;
    else if (!is_dir(t) && (flags & AT_REMOVEDIR)) rc = -ENOTDIR;
    else if (is_dir(t) && !dir_empty(t)) rc = -ENOTEMPTY;
    else if (t == cwd_inode() || t->refs > 1 + (is_dir(t) ? 1 : 0) + 1000000) rc = -EBUSY;
    else rc = vfs_unlink_child(dir, name);
    iput(dir);
    return rc;
}

static s64 do_renameat(int odir, u64 oname, int ndir, u64 nname, u32 flags) {
    struct inode *od, *nd;
    char on[256], nn[256];
    int r = parent_at(odir, oname, &od, on);
    if (r) return r;
    r = parent_at(ndir, nname, &nd, nn);
    if (r) { iput(od); return r; }
    s64 rc = 0;
    struct inode *src = vfs_find_child(od, on), *dst = vfs_find_child(nd, nn);
    if (!src) rc = -ENOENT;
    else if (proc_inode(od) || proc_inode(nd)) rc = -EACCES;
    else if (!on[0] || !nn[0] || !strcmp(on, ".") || !strcmp(on, "..") || !strcmp(nn, ".") || !strcmp(nn, "..")) rc = -EINVAL;
    else if (src == dst) rc = 0;
    else if (is_dir(src) && is_ancestor(src, nd)) rc = -EINVAL;
    else if (dst && (flags & 1)) rc = -EEXIST; /* RENAME_NOREPLACE */
    else if (dst && is_dir(dst) && !is_dir(src)) rc = -EISDIR;
    else if (dst && !is_dir(dst) && is_dir(src)) rc = -ENOTDIR;
    else if (dst && is_dir(dst) && !dir_empty(dst)) rc = -ENOTEMPTY;
    else {
        iget(src);
        if (dst) vfs_unlink_child(nd, nn);
        rc = vfs_link_child(nd, nn, src);
        if (!rc) vfs_unlink_child(od, on);
        if (!rc && is_dir(src)) src->parent = nd;
        iput(src);
    }
    iput(od);
    iput(nd);
    return rc;
}

static s64 do_mkdirat(int dirfd, u64 upath, u32 mode) {
    struct inode *dir;
    char name[256];
    int r = parent_at(dirfd, upath, &dir, name);
    if (r) return r;
    s64 rc;
    if (!name[0] || !strcmp(name, ".") || !strcmp(name, "..") || vfs_find_child(dir, name)) rc = -EEXIST;
    else if (proc_inode(dir)) rc = -EACCES;
    else {
        struct inode *n = vfs_new_inode(S_IFDIR | (mode & ~current->fs->umask & 07777));
        if (!n) rc = -ENOMEM;
        else {
            n->uid = current->euid;
            n->gid = current->egid;
            rc = vfs_link_child(dir, name, n);
            iput(n);
        }
    }
    iput(dir);
    return rc;
}

static s64 do_mknodat(int dirfd, u64 upath, u32 mode, u64 dev) {
    u32 fmt = mode & S_IFMT;
    if (!fmt) fmt = S_IFREG;
    if (fmt != S_IFREG && fmt != S_IFIFO && fmt != S_IFSOCK) return -EPERM;
    struct inode *dir;
    char name[256];
    int r = parent_at(dirfd, upath, &dir, name);
    if (r) return r;
    s64 rc;
    if (!name[0] || vfs_find_child(dir, name)) rc = -EEXIST;
    else if (proc_inode(dir)) rc = -EACCES;
    else {
        struct inode *n = vfs_new_inode(fmt | (mode & ~current->fs->umask & 07777));
        if (!n) rc = -ENOMEM;
        else {
            n->rdev = (u32)dev;
            if (fmt == S_IFIFO) n->kind = IK_FIFO;
            rc = vfs_link_child(dir, name, n);
            iput(n);
        }
    }
    iput(dir);
    return rc;
}

static s64 do_symlinkat(u64 utarget, int dirfd, u64 upath) {
    char tgt[PATH_MAX];
    s64 n = strncpy_from_user(tgt, utarget, PATH_MAX);
    if (n < 0) return n;
    if (n == 0) return -ENOENT;
    struct inode *dir;
    char name[256];
    int r = parent_at(dirfd, upath, &dir, name);
    if (r) return r;
    s64 rc;
    if (!name[0] || vfs_find_child(dir, name)) rc = -EEXIST;
    else if (proc_inode(dir)) rc = -EACCES;
    else {
        struct inode *s = vfs_new_inode(S_IFLNK | 0777);
        if (!s) rc = -ENOMEM;
        else {
            s->link = kstrdup(tgt);
            s->size = (u64)n;
            rc = vfs_link_child(dir, name, s);
            iput(s);
        }
    }
    iput(dir);
    return rc;
}

static s64 do_linkat(int odir, u64 oname, int ndir, u64 nname, int flags) {
    struct inode *src;
    int r = resolve_at(odir, oname, (flags & AT_SYMLINK_FOLLOW) ? 0 : AT_SYMLINK_NOFOLLOW, &src);
    if (r) return r;
    if (is_dir(src) || proc_inode(src)) { iput(src); return -EPERM; }
    struct inode *dir;
    char name[256];
    r = parent_at(ndir, nname, &dir, name);
    if (r) { iput(src); return r; }
    s64 rc = name[0] ? vfs_link_child(dir, name, src) : -EEXIST;
    iput(dir);
    iput(src);
    return rc;
}

static s64 do_readlinkat(int dirfd, u64 upath, u64 ubuf, u64 bufsz) {
    if ((s64)bufsz <= 0) return -EINVAL;
    struct inode *i;
    int r = resolve_at(dirfd, upath, AT_SYMLINK_NOFOLLOW, &i);
    if (r) return r;
    char tmp[PATH_MAX];
    s64 n = vfs_readlink(i, tmp, sizeof tmp);
    iput(i);
    if (n < 0) return n;
    if ((u64)n > bufsz) n = (s64)bufsz;
    if (copy_to_user(ubuf, tmp, (u64)n)) return -EFAULT;
    return n;
}

static s64 do_chmodat(int dirfd, u64 upath, u32 mode, int flags) {
    struct inode *i;
    int r = resolve_at(dirfd, upath, flags, &i);
    if (r) return r;
    if (proc_inode(i)) { iput(i); return -EPERM; }
    i->mode = (i->mode & S_IFMT) | (mode & 07777);
    i->ctime = (s64)realtime_sec();
    iput(i);
    return 0;
}
static s64 do_chownat(int dirfd, u64 upath, u32 uid, u32 gid, int flags) {
    struct inode *i;
    int r = resolve_at(dirfd, upath, flags, &i);
    if (r) return r;
    if (uid != (u32)-1) i->uid = uid;
    if (gid != (u32)-1) i->gid = gid;
    iput(i);
    return 0;
}

static s64 do_utimensat(int dirfd, u64 upath, u64 utimes, int flags) {
    struct inode *i;
    int r;
    if (!upath) { struct file *f = fd_get(dirfd); if (!f || !f->ino) return -EBADF; i = iget(f->ino); }
    else if ((r = resolve_at(dirfd, upath, flags, &i))) return r;
    s64 now = (s64)realtime_sec();
    s64 a = now, m = now;
    if (utimes) {
        s64 ts[4];
        if (copy_from_user(ts, utimes, sizeof ts)) { iput(i); return -EFAULT; }
        if (ts[1] == ((1 << 30) - 2)) a = i->atime;
        else if (ts[1] != ((1 << 30) - 1)) a = ts[0];
        if (ts[3] == ((1 << 30) - 2)) m = i->mtime;
        else if (ts[3] != ((1 << 30) - 1)) m = ts[2];
    }
    i->atime = a;
    i->mtime = m;
    iput(i);
    return 0;
}

static s64 do_access(int dirfd, u64 upath, int mode, int flags) {
    struct inode *i;
    int r = resolve_at(dirfd, upath, flags, &i);
    if (r) return r;
    s64 rc = 0;
    if ((mode & 1) && (i->mode & S_IFMT) != S_IFDIR && !(i->mode & 0111)) rc = -EACCES;
    if ((mode & 2) && proc_inode(i)) rc = -EACCES;
    iput(i);
    return rc;
}

/* ---------------- fd plumbing ---------------- */
static s64 do_dup(int old, int newfd, int cloexec, int exact) {
    struct file *f = fd_get(old);
    if (!f) return -EBADF;
    if (exact) {
        if (newfd < 0 || newfd >= NFD || (u64)newfd >= current->rlim_nofile) return -EBADF;
        if (old == newfd) return newfd;
        struct file *o = current->files->fd[newfd];
        current->files->fd[newfd] = file_get(f);
        current->files->cloexec[newfd] = (u8)cloexec;
        if (o) file_put(o);
        return newfd;
    }
    int n = fd_install(file_get(f), newfd, cloexec);
    if (n < 0) file_put(f);
    return n;
}

static s64 do_pipe2(u64 uptr, u64 flags) {
    struct pipe *p = pipe_new();
    if (!p) return -ENOMEM;
    u32 fl = (u32)flags & O_NONBLOCK;
    struct file *rf = file_new(FT_PIPE_R, fl | O_RDONLY), *wf = file_new(FT_PIPE_W, fl | O_WRONLY);
    if (!rf || !wf) { pipe_free(p); return -ENOMEM; }
    rf->pipe = wf->pipe = p;
    p->readers = p->writers = 1;
    int rfd = fd_install(rf, 0, (flags & O_CLOEXEC) != 0);
    if (rfd < 0) { file_put(rf); file_put(wf); return rfd; }
    int wfd = fd_install(wf, 0, (flags & O_CLOEXEC) != 0);
    if (wfd < 0) { file_put(current->files->fd[rfd]); current->files->fd[rfd] = NULL; file_put(wf); return wfd; }
    int fds[2] = {rfd, wfd};
    if (copy_to_user(uptr, fds, 8)) {
        file_put(current->files->fd[rfd]); current->files->fd[rfd] = NULL;
        file_put(current->files->fd[wfd]); current->files->fd[wfd] = NULL;
        return -EFAULT;
    }
    return 0;
}

static s64 do_socketpair(u64 domain, u64 type, u64 uptr) {
    if (domain != 1) return -EAFNOSUPPORT;
    u32 fl = (u32)type & O_NONBLOCK;
    if ((type & 0xf) != 1 && (type & 0xf) != 5 && (type & 0xf) != 2) return -EPROTONOSUPPORT;
    struct pipe *p1 = pipe_new(), *p2 = pipe_new();
    struct file *a = file_new(FT_SOCK, fl | O_RDWR), *b = file_new(FT_SOCK, fl | O_RDWR);
    if (!p1 || !p2 || !a || !b) return -ENOMEM;
    a->pipe = p1; b->pipe = p2;
    a->peer = b; b->peer = a;
    p1->readers = p1->writers = 1;
    p2->readers = p2->writers = 1;
    int cl = (type & O_CLOEXEC) != 0;
    int fa = fd_install(a, 0, cl);
    int fb = fa < 0 ? fa : fd_install(b, 0, cl);
    if (fa < 0 || fb < 0) return fa < 0 ? fa : fb;
    int fds[2] = {fa, fb};
    return copy_to_user(uptr, fds, 8);
}

static s64 do_fcntl(int fd, u64 cmd, u64 arg) {
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    switch (cmd) {
    case 0: case 1030: { /* F_DUPFD, F_DUPFD_CLOEXEC */
        if ((s64)arg < 0 || arg >= NFD) return -EINVAL;
        int n = fd_install(file_get(f), (int)arg, cmd == 1030);
        if (n < 0) file_put(f);
        return n;
    }
    case 1: return current->files->cloexec[fd] ? 1 : 0;
    case 2: current->files->cloexec[fd] = (u8)(arg & 1); return 0;
    case 3: return (s64)(f->flags | O_LARGEFILE_FLAG);
    case 4: f->flags = (f->flags & ~(u32)(O_APPEND | O_NONBLOCK)) | ((u32)arg & (O_APPEND | O_NONBLOCK)); return 0;
    case 5: case 6: case 7: return 0; /* F_GETLK / F_SETLK / F_SETLKW: locks always succeed (no contention possible) */
    case 8: case 9: case 15: case 16: return 0;
    case 1031: return PIPE_SZ_REPORT;
    case 1032: return PIPE_SZ_REPORT;
    case 1033: case 1034: return 0;
    }
    return -EINVAL;
}

static s64 do_ioctl(int fd, u64 req, u64 arg) {
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    if (req == 0x5421) { /* FIONBIO */
        u32 v;
        if (copy_from_user(&v, arg, 4)) return -EFAULT;
        if (v) f->flags |= O_NONBLOCK;
        else f->flags &= ~(u32)O_NONBLOCK;
        return 0;
    }
    if (req == 0x5451) { current->files->cloexec[fd] = 1; return 0; }
    if (req == 0x5450) { current->files->cloexec[fd] = 0; return 0; }
    if (f->type == FT_TTY) return tty_ioctl(req, arg);
    if (f->type == FT_INODE && f->ino && f->ino->kind == IK_DEVFB) return fb_ioctl(req, arg);
    if (f->type == FT_INODE && f->ino && f->ino->kind == IK_DEVEVENT) return evdev_ioctl(req, arg);
    if (f->type == FT_INODE && f->ino && f->ino->kind == IK_BLK) {
        u64 v;
        switch (req) {
        case 0x80081272: v = blk_size_of(f->ino); return copy_to_user(arg, &v, 8);                    /* BLKGETSIZE64 */
        case 0x1260: v = blk_size_of(f->ino) / 512; return copy_to_user(arg, &v, 8);                  /* BLKGETSIZE */
        case 0x1268: case 0x1277: { u32 s = blk_ssz_of(f->ino); return copy_to_user(arg, &s, 4); }    /* BLKSSZGET, BLKPBSZGET */
        case 0x1261: return blk_flush(f->ino);                                                        /* BLKFLSBUF */
        case 0x125F: return 0;                                                                        /* BLKRRPART */
        }
        return -ENOTTY;
    }
    if (req == 0x541B && f->type == FT_NET) { u32 v = ns_unread(f->priv); return copy_to_user(arg, &v, 4); }
    if (req == 0x541B && (f->type == FT_PIPE_R || f->type == FT_SOCK) && f->pipe) {
        u32 v = f->pipe->head - f->pipe->tail;
        return copy_to_user(arg, &v, 4);
    }
    if (req == 0x541B && f->ino && f->ino->kind == IK_RAM) {
        u32 v = f->pos < f->ino->size ? (u32)(f->ino->size - f->pos) : 0;
        return copy_to_user(arg, &v, 4);
    }
    return -ENOTTY;
}

/* ---------------- read/write families ---------------- */
static int can_read(struct file *f) { return (f->flags & O_ACCMODE) != O_WRONLY; }
static int can_write(struct file *f) { return (f->flags & O_ACCMODE) != O_RDONLY; }

static s64 rw_vec(int fd, u64 uiov, u64 cnt, int is_write, int use_off, s64 off) {
    struct file *f = fd_get(fd);
    if (!f) return -EBADF;
    if (is_write ? !can_write(f) : !can_read(f)) return -EBADF;
    if (cnt > 1024) return -EINVAL;
    if (!uaccess_ok(uiov, cnt * 16, 0)) return -EFAULT;
    s64 tot = 0;
    u64 saved = f->pos;
    if (use_off) f->pos = (u64)off;
    for (u64 i = 0; i < cnt; i++) {
        u64 b = ((u64 *)uiov)[i * 2], n = ((u64 *)uiov)[i * 2 + 1];
        if (!n) continue;
        if (!uaccess_ok(b, n, !is_write)) { if (!tot) tot = -EFAULT; break; }
        s64 got = is_write ? file_write(f, (void *)b, n) : file_read(f, (void *)b, n);
        if (got < 0) { if (!tot) tot = got; break; }
        tot += got;
        if ((u64)got < n) break;
    }
    if (use_off) f->pos = saved;
    return tot;
}

static s64 do_sendfile(int out_fd, int in_fd, u64 uoff, u64 cnt) {
    struct file *in = fd_get(in_fd), *out = fd_get(out_fd);
    if (!in || !out) return -EBADF;
    u64 saved = in->pos;
    if (uoff) {
        u64 o;
        if (copy_from_user(&o, uoff, 8)) return -EFAULT;
        in->pos = o;
    }
    u8 *buf = kmalloc(4096);
    if (!buf) return -ENOMEM;
    s64 tot = 0;
    while ((u64)tot < cnt) {
        u64 c = cnt - (u64)tot > 4096 ? 4096 : cnt - (u64)tot;
        s64 n = file_read(in, buf, c);
        if (n <= 0) { if (!tot && n < 0) tot = n; break; }
        s64 w = file_write(out, buf, (u64)n);
        if (w < 0) { if (!tot) tot = w; break; }
        tot += w;
        if (w < n) break;
    }
    kfree(buf);
    if (uoff) {
        u64 o = in->pos;
        in->pos = saved;
        copy_to_user(uoff, &o, 8);
    }
    return tot;
}

s64 fs_syscall(int nr, struct regs *r, int *ok) {
    *ok = 1;
    switch (nr) {
    case 0: { /* read */
        struct file *f = fd_get((int)A0);
        if (!f) return -EBADF;
        if (!can_read(f)) return -EBADF;
        if (A2 > 0x7ffff000) A2 = 0x7ffff000;
        if (!uaccess_ok(A1, A2, 1)) return -EFAULT;
        return file_read(f, (void *)A1, A2);
    }
    case 1: { /* write */
        struct file *f = fd_get((int)A0);
        if (!f) return -EBADF;
        if (!can_write(f)) return -EBADF;
        if (A2 > 0x7ffff000) A2 = 0x7ffff000;
        if (!uaccess_ok(A1, A2, 0)) return -EFAULT;
        return file_write(f, (void *)A1, A2);
    }
    case 17: case 18: { /* pread64 / pwrite64 */
        struct file *f = fd_get((int)A0);
        if (!f) return -EBADF;
        if (f->type != FT_INODE || !f->ino || f->ino->kind != IK_RAM) return -ESPIPE;
        if ((s64)A3 < 0) return -EINVAL;
        if (!uaccess_ok(A1, A2, nr == 17)) return -EFAULT;
        u64 saved = f->pos;
        f->pos = A3;
        s64 n = nr == 17 ? file_read(f, (void *)A1, A2) : file_write(f, (void *)A1, A2);
        f->pos = saved;
        return n;
    }
    case 19: return rw_vec((int)A0, A1, A2, 0, 0, 0);
    case 20: return rw_vec((int)A0, A1, A2, 1, 0, 0);
    case 295: case 327: return rw_vec((int)A0, A1, A2, 0, 1, (s64)A3);
    case 296: case 328: return rw_vec((int)A0, A1, A2, 1, 1, (s64)A3);
    case 2: return do_openat(AT_FDCWD, A0, A1, A2);
    case 85: return do_openat(AT_FDCWD, A0, O_CREAT | O_WRONLY | O_TRUNC, A1);
    case 257: return do_openat((int)A0, A1, A2, A3);
    case 437: { /* openat2: struct open_how {u64 flags, mode, resolve} */
        u64 how[3];
        if (A3 < 24 || copy_from_user(how, A2, 24)) return -EINVAL;
        return do_openat((int)A0, A1, how[0], how[1]);
    }
    case 3: { /* close */
        int fd = (int)A0;
        struct file *f = fd_get(fd);
        if (!f) return -EBADF;
        current->files->fd[fd] = NULL;
        current->files->cloexec[fd] = 0;
        file_put(f);
        return 0;
    }
    case 436: { /* close_range */
        u64 lo = A0, hi = A1 >= NFD ? NFD - 1 : A1;
        for (u64 fd = lo; fd <= hi && fd < NFD; fd++) {
            struct file *f = current->files->fd[fd];
            if (!f) continue;
            if (A2 & 4) { current->files->cloexec[fd] = 1; continue; } /* CLOSE_RANGE_CLOEXEC */
            current->files->fd[fd] = NULL;
            file_put(f);
        }
        return 0;
    }
    case 4: case 6: { /* stat, lstat */
        struct inode *i;
        char p[PATH_MAX];
        s64 e = get_path(A0, p);
        if (e) return e;
        int rc = vfs_lookup(cwd_inode(), p, nr == 4, &i);
        if (rc) return rc;
        s64 x = stat_ino(i, A1);
        iput(i);
        return x;
    }
    case 5: { struct file *f = fd_get((int)A0); return f ? fstat_file(f, A1) : -EBADF; }
    case 262: { /* newfstatat */
        if (A3 & AT_EMPTY_PATH) {
            char c;
            if (!copy_from_user(&c, A1, 1) && !c) {
                struct file *f = fd_get((int)A0);
                return f ? fstat_file(f, A2) : -EBADF;
            }
        }
        struct inode *i;
        int rc = resolve_at((int)A0, A1, (int)A3, &i);
        if (rc) return rc;
        s64 x = stat_ino(i, A2);
        iput(i);
        return x;
    }
    case 332: return do_statx((int)A0, A1, (int)A2, A3, A4);
    case 137: case 138: { /* statfs / fstatfs */
        u64 sf[15];
        memset(sf, 0, sizeof sf);
        sf[0] = 0x01021994; sf[1] = 4096;
        u64 rtot, ravail, rused;
        ramdisk_stat(&rtot, &ravail, &rused);
        sf[2] = rtot; sf[3] = rtot - rused; sf[4] = ravail; /* blocks / bfree / bavail: the whole root partition (128 MiB on the live medium); bavail is also limited by the RAM left */
        sf[5] = 65536; sf[6] = 65000; sf[8] = 255; sf[9] = 4096;
        return copy_to_user(A1, sf, sizeof sf);
    }
    case 8: { /* lseek */
        struct file *f = fd_get((int)A0);
        if (!f) return -EBADF;
        if (f->type != FT_INODE || !f->ino) return -ESPIPE;
        if (f->ino->kind == IK_DEVTTY) return -ESPIPE;
        u64 sz = (f->ino->kind == IK_PROC) ? f->blen : f->ino->size;
        s64 np;
        if (A2 == 0) np = (s64)A1;
        else if (A2 == 1) np = (s64)f->pos + (s64)A1;
        else if (A2 == 2) np = (s64)sz + (s64)A1;
        else return -EINVAL;
        if (np < 0) return -EINVAL;
        f->pos = (u64)np;
        if (is_dir(f->ino)) f->dpos = (u32)np;
        return np;
    }
    case 78: case 217: {
        struct file *f = fd_get((int)A0);
        if (!f) return -EBADF;
        return nr == 217 ? do_getdents64(f, A1, A2) : do_getdents_old(f, A1, A2);
    }
    case 79: { /* getcwd */
        char b[PATH_MAX];
        if (vfs_path_of(current->fs->cwd, b, sizeof b) < 0) return -ENOENT;
        u64 l = strlen(b) + 1;
        if (A1 < l) return -ERANGE;
        if (copy_to_user(A0, b, l)) return -EFAULT;
        return (s64)l;
    }
    case 80: { /* chdir */
        struct inode *i;
        char p[PATH_MAX];
        s64 e = get_path(A0, p);
        if (e) return e;
        int rc = vfs_lookup(cwd_inode(), p, 1, &i);
        if (rc) return rc;
        if (!is_dir(i)) { iput(i); return -ENOTDIR; }
        iput(current->fs->cwd);
        current->fs->cwd = i;
        return 0;
    }
    case 81: { /* fchdir */
        struct file *f = fd_get((int)A0);
        if (!f || !f->ino) return -EBADF;
        if (!is_dir(f->ino)) return -ENOTDIR;
        iput(current->fs->cwd);
        current->fs->cwd = iget(f->ino);
        return 0;
    }
    case 161: return -EPERM; /* chroot */
    case 21: return do_access(AT_FDCWD, A0, (int)A1, 0);
    case 269: return do_access((int)A0, A1, (int)A2, 0);
    case 439: return do_access((int)A0, A1, (int)A2, (int)A3);
    case 83: return do_mkdirat(AT_FDCWD, A0, (u32)A1);
    case 258: return do_mkdirat((int)A0, A1, (u32)A2);
    case 84: return do_unlinkat(AT_FDCWD, A0, AT_REMOVEDIR);
    case 87: return do_unlinkat(AT_FDCWD, A0, 0);
    case 263: return do_unlinkat((int)A0, A1, (int)A2);
    case 82: return do_renameat(AT_FDCWD, A0, AT_FDCWD, A1, 0);
    case 264: return do_renameat((int)A0, A1, (int)A2, A3, 0);
    case 316: return do_renameat((int)A0, A1, (int)A2, A3, (u32)A4);
    case 86: return do_linkat(AT_FDCWD, A0, AT_FDCWD, A1, 0);
    case 265: return do_linkat((int)A0, A1, (int)A2, A3, (int)A4);
    case 88: return do_symlinkat(A0, AT_FDCWD, A1);
    case 266: return do_symlinkat(A0, (int)A1, A2);
    case 89: return do_readlinkat(AT_FDCWD, A0, A1, A2);
    case 267: return do_readlinkat((int)A0, A1, A2, A3);
    case 133: return do_mknodat(AT_FDCWD, A0, (u32)A1, A2);
    case 259: return do_mknodat((int)A0, A1, (u32)A2, A3);
    case 90: return do_chmodat(AT_FDCWD, A0, (u32)A1, 0);
    case 268: case 452: return do_chmodat((int)A0, A1, (u32)A2, 0);
    case 91: { struct file *f = fd_get((int)A0); if (!f || !f->ino) return -EBADF; f->ino->mode = (f->ino->mode & S_IFMT) | ((u32)A1 & 07777); return 0; }
    case 92: return do_chownat(AT_FDCWD, A0, (u32)A1, (u32)A2, 0);
    case 94: return do_chownat(AT_FDCWD, A0, (u32)A1, (u32)A2, AT_SYMLINK_NOFOLLOW);
    case 260: return do_chownat((int)A0, A1, (u32)A2, (u32)A3, (int)A4);
    case 93: { struct file *f = fd_get((int)A0); if (!f || !f->ino) return -EBADF; if ((u32)A1 != (u32)-1) f->ino->uid = (u32)A1; if ((u32)A2 != (u32)-1) f->ino->gid = (u32)A2; return 0; }
    case 95: { u32 old = current->fs->umask; current->fs->umask = (u32)A0 & 0777; return old; }
    case 76: { /* truncate */
        struct inode *i;
        char p[PATH_MAX];
        s64 e = get_path(A0, p);
        if (e) return e;
        int rc = vfs_lookup(cwd_inode(), p, 1, &i);
        if (rc) return rc;
        if (is_dir(i)) { iput(i); return -EISDIR; }
        rc = i->kind == IK_RAM ? ino_truncate(i, A1) : -EINVAL;
        iput(i);
        return rc;
    }
    case 77: { /* ftruncate */
        struct file *f = fd_get((int)A0);
        if (!f || !f->ino) return -EBADF;
        if (!can_write(f)) return -EINVAL;
        return f->ino->kind == IK_RAM ? ino_truncate(f->ino, A1) : -EINVAL;
    }
    case 285: { /* fallocate */
        struct file *f = fd_get((int)A0);
        if (!f || !f->ino) return -EBADF;
        if (A1 == 0 && f->ino->kind == IK_RAM && A2 + A3 > f->ino->size) return ino_truncate(f->ino, A2 + A3);
        return 0;
    }
    case 32: return do_dup((int)A0, 0, 0, 0);
    case 33: return do_dup((int)A0, (int)A1, 0, 1);
    case 292: return do_dup((int)A0, (int)A1, (A2 & O_CLOEXEC) != 0, 1);
    case 22: return do_pipe2(A0, 0);
    case 293: return do_pipe2(A0, A1);
    case 53: return do_socketpair(A0, A1, A3);
    case 72: return do_fcntl((int)A0, A1, A2);
    case 16: return do_ioctl((int)A0, A1, A2);
    case 40: return do_sendfile((int)A0, (int)A1, A2, A3);
    case 326: { /* copy_file_range(fd_in, off_in, fd_out, off_out, len, flags) */
        struct file *in = fd_get((int)A0), *out = fd_get((int)A2);
        if (!in || !out) return -EBADF;
        u64 si = in->pos, so = out->pos, v;
        if (A1) { if (copy_from_user(&v, A1, 8)) return -EFAULT; in->pos = v; }
        if (A3) { if (copy_from_user(&v, A3, 8)) return -EFAULT; out->pos = v; }
        u8 *buf = kmalloc(4096);
        if (!buf) return -ENOMEM;
        s64 tot = 0;
        while ((u64)tot < A4) {
            u64 c = A4 - (u64)tot > 4096 ? 4096 : A4 - (u64)tot;
            s64 n = file_read(in, buf, c);
            if (n <= 0) break;
            s64 w = file_write(out, buf, (u64)n);
            if (w <= 0) break;
            tot += w;
        }
        kfree(buf);
        if (A1) { v = in->pos; copy_to_user(A1, &v, 8); in->pos = si; }
        if (A3) { v = out->pos; copy_to_user(A3, &v, 8); out->pos = so; }
        return tot;
    }
    case 280: return do_utimensat((int)A0, A1, A2, (int)A3);
    case 132: case 235: { /* utime / utimes */
        struct inode *i;
        char p[PATH_MAX];
        s64 e = get_path(A0, p);
        if (e) return e;
        int rc = vfs_lookup(cwd_inode(), p, 1, &i);
        if (rc) return rc;
        s64 t[4] = {(s64)realtime_sec(), 0, (s64)realtime_sec(), 0};
        if (A1) {
            if (nr == 132) { u64 u[2]; if (!copy_from_user(u, A1, 16)) { t[0] = (s64)u[0]; t[2] = (s64)u[1]; } }
            else { u64 u[4]; if (!copy_from_user(u, A1, 32)) { t[0] = (s64)u[0]; t[2] = (s64)u[2]; } }
        }
        i->atime = t[0];
        i->mtime = t[2];
        iput(i);
        return 0;
    }
    case 261: { /* futimesat(dirfd, path, tv[2]) */
        struct inode *i;
        int rc = resolve_at((int)A0, A1, 0, &i);
        if (rc) return rc;
        u64 u[4];
        s64 now = (s64)realtime_sec();
        i->atime = i->mtime = now;
        if (A2 && !copy_from_user(u, A2, 32)) { i->atime = (s64)u[0]; i->mtime = (s64)u[2]; }
        iput(i);
        return 0;
    }
    case 74: case 75: case 306: { /* fsync fdatasync syncfs: push the drive's write cache out for block devices */
        struct file *f = fd_get((int)A0);
        if (f && f->type == FT_INODE && f->ino && f->ino->kind == IK_BLK) return blk_flush(f->ino);
        return 0;
    }
    case 162: blk_flush_all(); return 0; /* sync */
    case 277: case 73: case 221: case 187: return 0; /* fsync fdatasync sync syncfs sync_file_range flock fadvise readahead */
    case 319: { /* memfd_create */
        struct inode *i = vfs_new_inode(S_IFREG | 0777);
        if (!i) return -ENOMEM;
        i->nlink = 0;
        struct file *f = file_new(FT_INODE, O_RDWR);
        if (!f) { iput(i); return -ENOMEM; }
        f->ino = i;
        int fd = fd_install(f, 0, (A1 & 1) != 0);
        if (fd < 0) file_put(f);
        return fd;
    }
    case 284: case 290: { /* eventfd, eventfd2 */
        u32 flags = nr == 290 ? (u32)A1 : 0;
        struct file *f = file_new(FT_EVENTFD, O_RDWR | (flags & O_NONBLOCK) | ((flags & 1) ? 0x40000000 : 0));
        if (!f) return -ENOMEM;
        f->val = A0;
        int fd = fd_install(f, 0, (flags & O_CLOEXEC) != 0);
        if (fd < 0) file_put(f);
        return fd;
    }
    case 165: { /* mount: accept the pseudo filesystems init scripts mount, ignore the rest */
        char t[32];
        if (A2 && strncpy_from_user(t, A2, sizeof t) >= 0) {
            static const char *ok_fs[] = {"proc", "sysfs", "devtmpfs", "tmpfs", "devpts", "cgroup", "cgroup2", "mqueue",
                                          "debugfs", "securityfs", "configfs", "ramfs", "efivarfs", "bpf", NULL};
            for (int k = 0; ok_fs[k]; k++)
                if (!strcmp(t, ok_fs[k])) return 0;
            return -ENODEV;
        }
        return (A3 & 0x1000) || (A3 & 0x4000) ? 0 : -EINVAL; /* MS_REMOUNT / MS_BIND-ish */
    }
    case 166: return 0; /* umount2 */
    case 155: case 167: case 168: return -EPERM; /* pivot_root swapon swapoff */
    case 188: case 189: case 190: return -EOPNOTSUPP;               /* setxattr family */
    case 191: case 192: case 193: return -ENODATA;                  /* getxattr family */
    case 194: case 195: case 196: return 0;                         /* listxattr family */
    case 197: case 198: case 199: return -ENODATA;                  /* removexattr family */
    case 253: case 254: case 255: case 294: return -ENOSYS;         /* inotify */
    case 300: case 301: return -ENOSYS;                             /* fanotify */
    case 275: case 276: case 278: return -EINVAL;                   /* splice tee vmsplice */
    case 134: case 136: case 139: return -ENOSYS;                   /* uselib ustat sysfs */
    case 179: case 443: return -ENOSYS;                             /* quotactl */
    case 303: case 304: return -EOPNOTSUPP;                         /* name_to_handle_at / open_by_handle_at */
    case 428: case 429: case 430: case 431: case 432: case 433: case 442: return -ENOSYS; /* new mount API */
    }
    *ok = 0;
    return 0;
}
