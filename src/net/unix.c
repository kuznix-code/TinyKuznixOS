/* TinyKuznixOS - AF_UNIX stream sockets with names (filesystem paths and abstract "@" names), built on the same pipe pairs as
 * socketpair(). Enough for X11/Xlib/xcb (/tmp/.X11-unix/X0), D-Bus-style daemons and local IPC; no SCM_RIGHTS fd passing.
 * The name registry is in memory only (no inode is created): connect() finds the listener by name, bind() reserves it. */
#include "../tk.h"

#define UMAX 32
#define UQ 16
struct usock { int state; int slot; };         /* 0 new, 1 bound, 2 listening, 3 connected */
struct uname { int used; u32 klen; char key[110]; struct file *owner; struct file *q[UQ]; int qn; };
static struct uname tab[UMAX];

static int key_of(u64 uaddr, u64 len, char *key, u32 *klen) {
    if (len < 3 || len > 110) return -EINVAL;
    char b[112] = {0};
    if (copy_from_user(b, uaddr, len)) return -EFAULT;
    if (b[0] != 1 || b[1] != 0) return -EAFNOSUPPORT;
    u32 n = (u32)len - 2;
    if (b[2]) { while (n && b[2 + n - 1] == 0) n--; } /* path: stop at the NUL */
    memcpy(key, b + 2, n); *klen = n;
    return 0;
}
static struct uname *find(const char *key, u32 klen) {
    for (int i = 0; i < UMAX; i++) if (tab[i].used && tab[i].klen == klen && !memcmp(tab[i].key, key, klen)) return &tab[i];
    return NULL;
}
static struct usock *us(struct file *f) { return (struct usock *)f->priv; }

s64 unix_socket(u64 type, int nb, int cl) {
    int t = (int)(type & 0xF);
    if (t != 1 && t != 5) return -94;
    struct file *f = file_new(FT_SOCK, O_RDWR | (nb ? O_NONBLOCK : 0));
    struct usock *u = kmalloc(sizeof *u);
    if (!f || !u) return -ENOMEM;
    memset(u, 0, sizeof *u);
    f->priv = u;
    int fd = fd_install(f, 0, cl);
    if (fd < 0) file_put(f);
    return fd;
}
int unix_is(struct file *f) { return f->type == FT_SOCK && f->priv != NULL; }
s64 unix_bind(struct file *f, u64 uaddr, u64 len) {
    struct usock *u = us(f);
    if (u->state != 0) return -EINVAL;
    char key[110]; u32 kl;
    int e = key_of(uaddr, len, key, &kl);
    if (e) return e;
    if (find(key, kl)) return -EADDRINUSE;
    for (int i = 0; i < UMAX; i++) if (!tab[i].used) {
        memset(&tab[i], 0, sizeof tab[i]);
        tab[i].used = 1; tab[i].klen = kl; memcpy(tab[i].key, key, kl); tab[i].owner = f;
        u->state = 1; u->slot = i;
        return 0;
    }
    return -ENOMEM;
}
s64 unix_listen(struct file *f) {
    struct usock *u = us(f);
    if (u->state != 1) return -EINVAL;
    u->state = 2;
    return 0;
}
s64 unix_connect(struct file *f, u64 uaddr, u64 len) {
    struct usock *u = us(f);
    if (u->state == 3) return -EISCONN;
    if (u->state != 0) return -EINVAL;
    char key[110]; u32 kl;
    int e = key_of(uaddr, len, key, &kl);
    if (e) return e;
    struct uname *n = find(key, kl);
    if (!n || us(n->owner)->state != 2) return -ECONNREFUSED;
    if (n->qn >= UQ) return -EAGAIN;
    struct pipe *p1 = pipe_new(), *p2 = pipe_new();
    struct file *b = file_new(FT_SOCK, O_RDWR);
    if (!p1 || !p2 || !b) return -ENOMEM;
    f->pipe = p1; b->pipe = p2; f->peer = b; b->peer = f;
    p1->readers = p1->writers = 1; p2->readers = p2->writers = 1;
    u->state = 3;
    n->q[n->qn++] = b;
    wake_chan(&io_event);
    return 0;
}
s64 unix_accept(struct file *f, int flags4, int *cl) {
    struct usock *u = us(f);
    if (u->state != 2) return -EINVAL;
    struct uname *n = &tab[u->slot];
    while (!n->qn) {
        if (f->flags & O_NONBLOCK) return -EAGAIN;
        if (signal_pending(current)) return -ERESTARTSYS;
        sleep_on(&io_event);
    }
    struct file *b = n->q[0];
    memmove(n->q, n->q + 1, sizeof(n->q[0]) * (UQ - 1));
    n->qn--;
    if (flags4 & 04000) b->flags |= O_NONBLOCK;
    int fd = fd_install(b, 0, (flags4 & 02000000) != 0);
    (void)cl;
    if (fd < 0) { file_put(b); }
    return fd;
}
int unix_pending(struct file *f) { struct usock *u = us(f); return u->state == 2 && tab[u->slot].qn > 0; }
s64 unix_name(struct file *f, u64 uaddr, u64 ulen, int peer) {
    struct usock *u = us(f);
    u8 b[112] = {1, 0};
    u32 n = 2;
    if (!peer && u->state >= 1 && u->state != 3) { struct uname *t = &tab[u->slot]; memcpy(b + 2, t->key, t->klen); n += t->klen; }
    u32 have = 0;
    if (!uaddr) return -EFAULT;
    if (copy_from_user(&have, ulen, 4)) return -EFAULT;
    if (copy_to_user(uaddr, b, have < n ? have : n)) return -EFAULT;
    return copy_to_user(ulen, &n, 4);
}
void unix_release(struct file *f) {
    struct usock *u = us(f);
    if (!u) return;
    if (u->state == 1 || u->state == 2) {
        struct uname *n = &tab[u->slot];
        for (int i = 0; i < n->qn; i++) file_put(n->q[i]);
        memset(n, 0, sizeof *n);
    }
    kfree(u);
    f->priv = NULL;
}
