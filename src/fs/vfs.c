/* TinyKuznixOS - in-memory VFS: a writable tmpfs-style tree seeded from the initrd tar, plus device nodes and /proc.
 * Regular files either point straight into the initrd image (read-only data, zero copy) or own page arrays; the first
 * write to an initrd-backed file copies it. */
#include "../tk.h"

static struct inode *root;
static u64 next_ino = 2;

/* ---- ramdisk accounting: the root filesystem and every tmpfs share one RAM disk that is 128 MiB on every system ----
 * rd_used counts the pages of file data that were written (or copied on first write); initrd-backed files are free, so
 * `df` on a freshly booted live system shows ~0 MB used (the initrd's RAM is still counted in the memory figures). */
static u64 rd_used;
u64 ramdisk_pages = RAMDISK_PAGES;
/* an installed system sizes its root to the partition it was installed on (rootsize=<MiB>): `df` shows the whole partition and
 * writes are limited by that (or, as always, by the RAM that is really left) */
void ramdisk_set_mib(u64 mib) { if (mib >= 16 && mib < (1ULL << 40)) ramdisk_pages = mib << 8; }
static inline u64 npages(u64 bytes) { return (bytes + PAGE - 1) / PAGE; }
void ramdisk_stat(u64 *total, u64 *avail, u64 *used) {
    u64 f = rd_used < ramdisk_pages ? ramdisk_pages - rd_used : 0;
    u64 phys = mm_free_pages();
    if (f > phys) f = phys; /* not enough RAM left to back it: report what can really be written */
    *total = ramdisk_pages;
    *avail = f;
    *used = rd_used < ramdisk_pages ? rd_used : ramdisk_pages; /* what is really stored; avail may be smaller than total-used when RAM is the limit */
}

struct inode *iget(struct inode *i) {
    if (i) i->refs++;
    return i;
}

static void ino_free_data(struct inode *i) {
    for (u64 k = 0; k < i->npg; k++)
        if (i->pg[k]) { page_free(i->pg[k]); if (rd_used) rd_used--; }
    kfree(i->pg);
    i->pg = NULL;
    i->npg = 0;
}

void iput(struct inode *i) {
    if (!i) return;
    if (--i->refs > 0) return;
    if (i->pipe) pipe_free(i->pipe);
    ino_free_data(i);
    kfree(i->link);
    for (struct dent *d = i->kids; d;) {
        struct dent *n = d->next;
        iput(d->ino);
        kfree(d);
        d = n;
    }
    kfree(i);
}

struct inode *vfs_new_inode(u32 mode) {
    struct inode *i = kzalloc(sizeof *i);
    if (!i) return NULL;
    i->ino = next_ino++;
    i->mode = mode;
    i->refs = 1;
    i->nlink = ((mode & S_IFMT) == S_IFDIR) ? 1 : 0; /* vfs_link_child adds the directory entry */
    i->atime = i->mtime = i->ctime = (s64)realtime_sec();
    return i;
}

struct inode *vfs_find_child(struct inode *dir, const char *name) {
    for (struct dent *d = dir->kids; d; d = d->next)
        if (!strcmp(d->name, name)) return d->ino;
    return NULL;
}

int vfs_link_child(struct inode *dir, const char *name, struct inode *ino) {
    if ((dir->mode & S_IFMT) != S_IFDIR) return -ENOTDIR;
    if (vfs_find_child(dir, name)) return -EEXIST;
    struct dent *d = kmalloc(sizeof *d + strlen(name));
    if (!d) return -ENOMEM;
    strcpy(d->name, name);
    d->ino = iget(ino);
    d->next = NULL;
    struct dent **pp = &dir->kids;
    while (*pp) pp = &(*pp)->next;
    *pp = d;
    ino->nlink++;
    if ((ino->mode & S_IFMT) == S_IFDIR) {
        ino->parent = dir;
        dir->nlink++;
    }
    dir->mtime = dir->ctime = (s64)realtime_sec();
    return 0;
}

int vfs_unlink_child(struct inode *dir, const char *name) {
    for (struct dent **pp = &dir->kids; *pp; pp = &(*pp)->next) {
        struct dent *d = *pp;
        if (strcmp(d->name, name)) continue;
        *pp = d->next;
        struct inode *i = d->ino;
        if (i->nlink) i->nlink--;
        if ((i->mode & S_IFMT) == S_IFDIR && dir->nlink) dir->nlink--;
        dir->mtime = dir->ctime = (s64)realtime_sec();
        kfree(d);
        iput(i);
        return 0;
    }
    return -ENOENT;
}

struct inode *vfs_root(void) { return root; }

/* ---------- file data ---------- */
static int ino_grow(struct inode *i, u64 npg) {
    if (npg <= i->npg) return 0;
    u8 **np = krealloc(i->pg, npg * sizeof(u8 *));
    if (!np) return -ENOMEM;
    for (u64 k = i->npg; k < npg; k++) np[k] = NULL;
    i->pg = np;
    i->npg = npg;
    return 0;
}

static int ino_own(struct inode *i) { /* copy initrd-backed data into pages */
    if (!i->ext) return 0;
    u64 n = (i->size + PAGE - 1) / PAGE;
    if (ino_grow(i, n)) return -ENOMEM;
    for (u64 k = 0; k < n; k++) {
        u8 *p = page_alloc();
        if (!p) return -ENOMEM;
        u64 c = i->size - k * PAGE;
        memcpy(p, i->ext + k * PAGE, c > PAGE ? PAGE : c);
        i->pg[k] = p;
        rd_used++; /* the copy is charged page by page */
    }
    i->ext = NULL;
    return 0;
}

int ino_read(struct inode *i, u64 off, void *buf, u64 n) {
    if (off >= i->size) return 0;
    if (n > i->size - off) n = i->size - off;
    u8 *o = buf;
    u64 done = 0;
    if (i->ext) {
        memcpy(o, i->ext + off, n);
        return (int)n;
    }
    while (done < n) {
        u64 pi = (off + done) / PAGE, po = (off + done) % PAGE, c = PAGE - po;
        if (c > n - done) c = n - done;
        if (pi < i->npg && i->pg[pi]) memcpy(o + done, i->pg[pi] + po, c);
        else memset(o + done, 0, c);
        done += c;
    }
    return (int)n;
}

s64 ino_write(struct inode *i, u64 off, const void *buf, u64 n) {
    if (!n) return 0;
    if (off + n > (1ULL << 31)) return -EFBIG;
    if (ino_own(i)) return -ENOSPC;
    u64 need = (off + n + PAGE - 1) / PAGE;
    if (ino_grow(i, need)) return -ENOSPC;
    const u8 *s = buf;
    u64 done = 0;
    while (done < n) {
        u64 pi = (off + done) / PAGE, po = (off + done) % PAGE, c = PAGE - po;
        if (c > n - done) c = n - done;
        if (!i->pg[pi]) {
            if (rd_used >= ramdisk_pages) return done ? (s64)done : -ENOSPC; /* the root filesystem is full */
            i->pg[pi] = page_alloc();
            if (!i->pg[pi]) return done ? (s64)done : -ENOSPC;
            rd_used++;
        }
        memcpy(i->pg[pi] + po, s + done, c);
        done += c;
    }
    if (off + n > i->size) i->size = off + n;
    i->mtime = i->ctime = (s64)realtime_sec();
    return (s64)n;
}

int ino_truncate(struct inode *i, u64 size) {
    if (size == i->size) return 0;
    if (ino_own(i)) return -ENOSPC;
    if (size < i->size) {
        u64 keep = (size + PAGE - 1) / PAGE;
        for (u64 k = keep; k < i->npg; k++)
            if (i->pg[k]) { page_free(i->pg[k]); i->pg[k] = NULL; if (rd_used) rd_used--; }
        if (size % PAGE && keep && i->pg[keep - 1]) memset(i->pg[keep - 1] + size % PAGE, 0, PAGE - size % PAGE);
    } else if (ino_grow(i, (size + PAGE - 1) / PAGE)) return -ENOSPC;
    i->size = size;
    i->mtime = i->ctime = (s64)realtime_sec();
    return 0;
}

/* ---------- path walking ---------- */
static struct inode *child_of(struct inode *dir, const char *name) { /* returns +1 ref or NULL */
    if (dir->kind == IK_PROC || dir->kind == IK_PROCDIR) {
        struct inode *o = NULL;
        return procfs_lookup(dir, name, &o) == 0 ? o : NULL;
    }
    return iget(vfs_find_child(dir, name));
}

static int lookup_d(struct inode *cwd, const char *path, int follow, struct inode **out, int depth) {
    if (depth > 20) return -ELOOP;
    if (!path[0]) return -ENOENT;
    struct inode *cur = iget(path[0] == '/' ? root : cwd);
    const char *p = path;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *q = p;
        while (*q && *q != '/') q++;
        u64 L = (u64)(q - p);
        int last = 1;
        for (const char *z = q; *z; z++)
            if (*z != '/') { last = 0; break; }
        int trailing_slash = last && *q == '/';
        if ((cur->mode & S_IFMT) != S_IFDIR) { iput(cur); return -ENOTDIR; }
        if (L >= 256) { iput(cur); return -ENAMETOOLONG; }
        char name[256];
        memcpy(name, p, L);
        name[L] = 0;
        p = q;
        if (L == 1 && name[0] == '.') continue;
        struct inode *nx;
        if (L == 2 && name[0] == '.' && name[1] == '.') {
            nx = iget(cur->parent && cur != root ? cur->parent : root);
        } else {
            nx = child_of(cur, name);
            if (!nx) { iput(cur); return -ENOENT; }
        }
        if ((nx->mode & S_IFMT) == S_IFLNK && (!last || follow || trailing_slash)) {
            struct inode *res = NULL;
            int r = lookup_d(cur, nx->link ? nx->link : "", 1, &res, depth + 1);
            iput(nx);
            if (r) { iput(cur); return r; }
            nx = res;
        }
        iput(cur);
        cur = nx;
        if (trailing_slash && (cur->mode & S_IFMT) != S_IFDIR) { iput(cur); return -ENOTDIR; }
    }
    *out = cur;
    return 0;
}

int vfs_lookup(struct inode *cwd, const char *path, int follow, struct inode **out) {
    return lookup_d(cwd, path, follow, out, 0);
}

int vfs_lookup_parent(struct inode *cwd, const char *path, struct inode **dir, char *name) {
    char tmp[512];
    u64 n = strlen(path);
    if (!n) return -ENOENT;
    if (n >= sizeof tmp) return -ENAMETOOLONG;
    memcpy(tmp, path, n + 1);
    while (n > 1 && tmp[n - 1] == '/') tmp[--n] = 0;
    char *sl = strrchr(tmp, '/');
    const char *dpath, *last;
    if (!sl) { dpath = "."; last = tmp; }
    else if (sl == tmp) { dpath = "/"; last = tmp + 1; }
    else { *sl = 0; dpath = tmp; last = sl + 1; }
    if (strlen(last) >= 256) return -ENAMETOOLONG;
    struct inode *d;
    int r = lookup_d(cwd, dpath, 1, &d, 0);
    if (r) return r;
    if ((d->mode & S_IFMT) != S_IFDIR) { iput(d); return -ENOTDIR; }
    strcpy(name, last);
    *dir = d;
    return 0;
}

int vfs_mkdir(struct inode *cwd, const char *path, u32 mode) {
    struct inode *d;
    char name[256];
    int r = vfs_lookup_parent(cwd, path, &d, name);
    if (r) return r;
    if (!name[0] || !strcmp(name, ".") || !strcmp(name, "..") || vfs_find_child(d, name)) { iput(d); return -EEXIST; }
    if (d->kind == IK_PROC || d->kind == IK_PROCDIR) { iput(d); return -EACCES; }
    struct inode *n = vfs_new_inode(S_IFDIR | (mode & 07777));
    if (!n) { iput(d); return -ENOMEM; }
    r = vfs_link_child(d, name, n);
    iput(n);
    iput(d);
    return r;
}

int vfs_path_of(struct inode *i, char *buf, int max) {
    char tmp[512];
    int pos = (int)sizeof tmp - 1;
    tmp[pos] = 0;
    struct inode *c = i;
    if (c == root) { strncpy0(buf, "/", (u64)max); return 1; }
    while (c != root) {
        struct inode *par = c->parent;
        if (!par) { strncpy0(buf, "(unreachable)", (u64)max); return -ENOENT; }
        const char *nm = NULL;
        if (par->kind == IK_PROC || par->kind == IK_PROCDIR) {
            static char pn[24];
            ksnprintf(pn, sizeof pn, "%d", c->pid);
            nm = c->pk == 1 ? pn : "x";
        } else {
            for (struct dent *d = par->kids; d; d = d->next)
                if (d->ino == c) { nm = d->name; break; }
        }
        if (!nm) { strncpy0(buf, "(deleted)", (u64)max); return -ENOENT; }
        int l = (int)strlen(nm);
        if (pos - l - 1 < 0) return -ERANGE;
        pos -= l;
        memcpy(tmp + pos, nm, (u64)l);
        tmp[--pos] = '/';
        c = par;
    }
    strncpy0(buf, tmp + pos, (u64)max);
    return (int)strlen(buf);
}

void vfs_stat(struct inode *i, u64 *st) {
    memset(st, 0, 144);
    st[0] = 1;
    st[1] = i->ino;
    st[2] = i->nlink;
    ((u32 *)st)[6] = i->mode;
    ((u32 *)st)[7] = i->uid;
    ((u32 *)st)[8] = i->gid;
    st[5] = i->rdev;
    st[6] = i->size;
    st[7] = 4096;
    st[8] = (i->size + 511) / 512;
    st[9] = (u64)i->atime;
    st[11] = (u64)i->mtime;
    st[13] = (u64)i->ctime;
}

int vfs_readdir(struct inode *dir, u64 idx, char *name, u64 *ino, int *type) {
    if (dir->kind == IK_PROC || dir->kind == IK_PROCDIR) return procfs_readdir(dir, idx, name, ino, type);
    if (idx == 0) { strcpy(name, "."); *ino = dir->ino; *type = 4; return 0; }
    if (idx == 1) { strcpy(name, ".."); *ino = dir->parent ? dir->parent->ino : dir->ino; *type = 4; return 0; }
    u64 k = idx - 2;
    for (struct dent *d = dir->kids; d; d = d->next, k--) {
        if (k) continue;
        strncpy0(name, d->name, 256);
        *ino = d->ino->ino;
        u32 f = d->ino->mode & S_IFMT;
        *type = f == S_IFDIR ? 4 : f == S_IFLNK ? 10 : f == S_IFCHR ? 2 : f == S_IFIFO ? 1 : 8;
        return 0;
    }
    return -1;
}

s64 vfs_readlink(struct inode *i, char *buf, u64 n) {
    if ((i->mode & S_IFMT) != S_IFLNK || !i->link) return -EINVAL;
    u64 l = strlen(i->link);
    if (l > n) l = n;
    memcpy(buf, i->link, l);
    return (s64)l;
}

struct inode *vfs_mkdev(const char *path, u32 mode, int kind, u32 rdev) {
    struct inode *d, *ret = NULL;
    char name[256];
    if (vfs_lookup_parent(root, path, &d, name)) return NULL;
    struct inode *n = vfs_new_inode(mode);
    if (n) {
        ret = n;
        n->kind = kind;
        n->rdev = rdev;
        vfs_link_child(d, name, n);
        iput(n);
    }
    iput(d);
    return ret; /* still owned by its directory entry */
}

/* ---------- boot-time population from the initrd ---------- */
static struct inode *mkpath(const char *path, int want_dir_last, u32 mode, struct inode **parent_out, char *last_out) {
    /* walk/create all directories of `path`; returns the final directory (or parent of the last component) */
    struct inode *cur = root;
    char comp[256];
    const char *p = path;
    for (;;) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *q = p;
        while (*q && *q != '/') q++;
        u64 L = (u64)(q - p);
        if (L >= sizeof comp) L = sizeof comp - 1;
        memcpy(comp, p, L);
        comp[L] = 0;
        int is_last = 1;
        for (const char *z = q; *z; z++)
            if (*z != '/') { is_last = 0; break; }
        if (!strcmp(comp, ".")) { p = q; continue; }
        if (is_last && !want_dir_last) {
            *parent_out = cur;
            strcpy(last_out, comp);
            return cur;
        }
        struct inode *nx = vfs_find_child(cur, comp);
        if (!nx) {
            nx = vfs_new_inode(S_IFDIR | (mode & 07777));
            vfs_link_child(cur, comp, nx);
            iput(nx);
            nx = vfs_find_child(cur, comp);
        }
        if ((nx->mode & S_IFMT) == S_IFLNK && nx->link) { /* a symlinked directory in the archive (e.g. /lib -> usr/lib) */
            struct inode *res;
            if (!lookup_d(cur, nx->link, 1, &res, 0)) { nx = res; iput(res); }
        }
        cur = nx;
        p = q;
    }
    *parent_out = cur->parent ? cur->parent : root;
    last_out[0] = 0;
    return cur;
}

void vfs_init(const u8 *initrd, u64 size) {
    root = vfs_new_inode(S_IFDIR | 0755);
    root->parent = root;
    root->nlink = 2;
    tar_init(initrd, size);
    static char name[512], link[512];
    const u8 *data;
    u64 sz, off = 0;
    char type;
    u32 mode, maj, mnr;
    int nfiles = 0;
    while (!tar_next(&off, name, link, &data, &sz, &type, &mode, &maj, &mnr)) {
        struct inode *par = NULL;
        char last[256];
        if (type == '5') {
            struct inode *d = mkpath(name, 1, 0755, &par, last);
            if (d != root) d->mode = S_IFDIR | (mode & 07777);
            continue;
        }
        mkpath(name, 0, 0755, &par, last);
        if (!last[0]) continue;
        struct inode *ex = vfs_find_child(par, last);
        if (ex) vfs_unlink_child(par, last);
        struct inode *n = NULL;
        if (type == '0' || type == '7') {
            n = vfs_new_inode(S_IFREG | (mode & 07777));
            n->ext = data;
            n->size = sz; /* zero-copy initrd data is not charged to the ramdisk: a fresh live system shows ~0 MB used */
        } else if (type == '2') {
            n = vfs_new_inode(S_IFLNK | 0777);
            n->link = kstrdup(link);
            n->size = strlen(link);
        } else if (type == '1') {
            struct inode *t;
            if (!lookup_d(root, link, 0, &t, 0)) {
                vfs_link_child(par, last, t);
                iput(t);
                nfiles++;
            }
            continue;
        } else continue; /* device nodes in archives are ignored: the kernel creates its own */
        if (!n) continue;
        vfs_link_child(par, last, n);
        iput(n);
        nfiles++;
    }
    static const char *dirs[] = {"/dev", "/proc", "/sys", "/tmp", "/run", "/mnt", "/root", "/var", "/var/tmp", "/var/log",
                                 "/var/run", "/etc", "/bin", "/sbin", "/usr", "/usr/bin", "/home", "/lib", NULL};
    for (int i = 0; dirs[i]; i++) {
        struct inode *e;
        if (!lookup_d(root, dirs[i], 1, &e, 0)) { iput(e); continue; }
        vfs_mkdir(root, dirs[i], 0755);
    }
    struct inode *t;
    if (!lookup_d(root, "/tmp", 1, &t, 0)) { t->mode = S_IFDIR | 01777; iput(t); }
    if (!lookup_d(root, "/root", 1, &t, 0)) { t->mode = S_IFDIR | 0700; iput(t); }
    if (!lookup_d(root, "/proc", 1, &t, 0)) { t->kind = IK_PROC; iput(t); }
    vfs_mkdev("/dev/null", S_IFCHR | 0666, IK_DEVNULL, 0x0103);
    vfs_mkdev("/dev/zero", S_IFCHR | 0666, IK_DEVZERO, 0x0105);
    vfs_mkdev("/dev/full", S_IFCHR | 0666, IK_DEVFULL, 0x0107);
    vfs_mkdev("/dev/random", S_IFCHR | 0666, IK_DEVRANDOM, 0x0108);
    vfs_mkdev("/dev/urandom", S_IFCHR | 0666, IK_DEVRANDOM, 0x0109);
    vfs_mkdev("/dev/fb0", S_IFCHR | 0660, IK_DEVFB, 0x1D00);
    vfs_mkdir(root, "/dev/input", 0755);
    vfs_mkdev("/dev/input/event0", S_IFCHR | 0660, IK_DEVEVENT, 0x0D40);
    vfs_mkdev("/dev/tty", S_IFCHR | 0666, IK_DEVTTY, 0x0500);
    vfs_mkdev("/dev/console", S_IFCHR | 0600, IK_DEVTTY, 0x0501);
    vfs_mkdev("/dev/tty0", S_IFCHR | 0620, IK_DEVTTY, 0x0400);
    vfs_mkdev("/dev/tty1", S_IFCHR | 0620, IK_DEVTTY, 0x0401);
    vfs_mkdev("/dev/ttyS0", S_IFCHR | 0620, IK_DEVTTY, 0x0440);
    vfs_mkdev("/dev/ptmx", S_IFCHR | 0666, IK_DEVTTY, 0x0502);
    klog("vfs: %d initrd entries\n", nfiles);
}
