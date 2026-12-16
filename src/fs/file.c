/* TinyKuznixOS - open file descriptions, pipes, socketpairs, eventfd; blocking I/O built on sleep/wake */
#include "../tk.h"
#include "../net/net.h"

#define POLLIN 1
#define POLLPRI 2
#define POLLOUT 4
#define POLLERR 8
#define POLLHUP 0x10
#define POLLNVAL 0x20
#define PIPE_CAP 65536

struct file *file_new(int type, u32 flags) {
    struct file *f = kzalloc(sizeof *f);
    if (!f) return NULL;
    f->refs = 1;
    f->type = type;
    f->flags = flags;
    return f;
}
struct file *file_get(struct file *f) {
    if (f) f->refs++;
    return f;
}

struct pipe *pipe_new(void) {
    struct pipe *p = kzalloc(sizeof *p);
    if (!p) return NULL;
    p->buf = kmalloc(PIPE_CAP);
    if (!p->buf) { kfree(p); return NULL; }
    p->cap = PIPE_CAP;
    return p;
}
void pipe_free(struct pipe *p) {
    if (!p) return;
    kfree(p->buf);
    kfree(p);
}
static u32 pipe_avail(struct pipe *p) { return p->head - p->tail; }

void file_put(struct file *f) {
    if (!f || --f->refs > 0) return;
    if (f->type == FT_PIPE_R || f->type == FT_PIPE_W) {
        struct pipe *p = f->pipe;
        if (f->type == FT_PIPE_R) p->readers--;
        else p->writers--;
        if (!p->readers && !p->writers) {
            if (!f->ino) pipe_free(p); /* FIFO pipes belong to their inode */
        }
        wake_chan(&io_event);
    } else if (f->type == FT_SOCK) {
        unix_release(f);
        if (f->pipe) { f->pipe->readers--; }
        if (f->peer) {
            f->peer->pipe->writers--;
            f->peer->peer = NULL;
        }
        if (f->pipe && !f->pipe->readers && !f->pipe->writers) pipe_free(f->pipe);
        wake_chan(&io_event);
    }
    if (f->type == FT_NET) { ns_close(f->priv); wake_chan(&io_event); }
    if (f->ino && f->ino->kind == IK_DEVEVENT) evdev_close();
    if (f->ino) iput(f->ino);
    kfree(f->buf);
    kfree(f);
}

/* ---------- descriptor table ---------- */
int fd_install(struct file *f, int minfd, int cloexec) {
    struct files *t = current->files;
    int lim = (int)(current->rlim_nofile < NFD ? current->rlim_nofile : NFD);
    for (int i = minfd; i < lim; i++)
        if (!t->fd[i]) {
            t->fd[i] = f;
            t->cloexec[i] = (u8)cloexec;
            return i;
        }
    return -EMFILE;
}
struct file *fd_get(int fd) {
    if (fd < 0 || fd >= NFD) return NULL;
    return current->files->fd[fd];
}

/* ---------- reads ---------- */
static s64 pipe_read(struct pipe *p, struct file *f, void *buf, u64 n) {
    u8 *o = buf;
    for (;;) {
        u32 av = pipe_avail(p);
        if (av) {
            if (n > av) n = av;
            for (u64 i = 0; i < n; i++) o[i] = p->buf[(p->tail + i) & (p->cap - 1)];
            p->tail += (u32)n;
            wake_chan(&io_event);
            return (s64)n;
        }
        if (!p->writers) return 0;
        if (f->flags & O_NONBLOCK) return -EAGAIN;
        if (signal_pending(current)) return -ERESTARTSYS;
        sleep_on(&io_event);
    }
}
static s64 pipe_write(struct pipe *p, struct file *f, const void *buf, u64 n) {
    const u8 *s = buf;
    u64 done = 0;
    while (done < n) {
        if (!p->readers) {
            send_signal(current, SIGPIPE);
            return done ? (s64)done : -EPIPE;
        }
        u64 space = p->cap - pipe_avail(p);
        u64 want = n - done;
        if (space >= want || (space > 0 && want > 4096)) {
            u64 c = want < space ? want : space;
            for (u64 i = 0; i < c; i++) p->buf[(p->head + i) & (p->cap - 1)] = s[done + i];
            p->head += (u32)c;
            done += c;
            wake_chan(&io_event);
            continue;
        }
        if (f->flags & O_NONBLOCK) return done ? (s64)done : -EAGAIN;
        if (signal_pending(current)) return done ? (s64)done : -ERESTARTSYS;
        sleep_on(&io_event);
    }
    return (s64)done;
}

s64 file_read(struct file *f, void *kbuf, u64 n) {
    if (!n) return 0;
    switch (f->type) {
    case FT_TTY: return tty_read(f, kbuf, n);
    case FT_PIPE_R: return pipe_read(f->pipe, f, kbuf, n);
    case FT_PIPE_W: return -EBADF;
    case FT_SOCK: return f->pipe ? pipe_read(f->pipe, f, kbuf, n) : -ENOTCONN;
    case FT_NET: return ns_recv(f->priv, kbuf, n, (f->flags & O_NONBLOCK) != 0, NULL, NULL, 0);
    case FT_EVENTFD: {
        if (n < 8) return -EINVAL;
        while (!f->val) {
            if (f->flags & O_NONBLOCK) return -EAGAIN;
            if (signal_pending(current)) return -ERESTARTSYS;
            sleep_on(&io_event);
        }
        u64 v = (f->flags & 0x40000000) ? 1 : f->val; /* EFD_SEMAPHORE kept in bit 30 of flags */
        f->val -= v;
        memcpy(kbuf, &v, 8);
        wake_chan(&io_event);
        return 8;
    }
    case FT_NULL: return 0;
    case FT_INODE: break;
    default: return -EINVAL;
    }
    struct inode *i = f->ino;
    switch (i->kind) {
    case IK_DEVNULL: return 0;
    case IK_DEVZERO: case IK_DEVFULL: memset(kbuf, 0, n); return (s64)n;
    case IK_DEVRANDOM: for (u64 k = 0; k < n; k++) ((u8 *)kbuf)[k] = (u8)(tk_rand() >> 24); return (s64)n;
    case IK_DEVTTY: return tty_read(f, kbuf, n);
    case IK_DEVEVENT: return evdev_read(f, kbuf, n);
    case IK_DEVFB: return 0;
    case IK_PROC: case IK_PROCDIR:
        if ((i->mode & S_IFMT) == S_IFDIR) return -EISDIR;
        if (f->pos >= f->blen) return 0;
        if (n > f->blen - f->pos) n = f->blen - f->pos;
        memcpy(kbuf, f->buf + f->pos, n);
        f->pos += n;
        return (s64)n;
    case IK_FIFO: return -EBADF;
    case IK_BLK: { s64 r = blk_rw(i, f->pos, kbuf, n, 0); if (r > 0) f->pos += (u64)r; return r; }
    }
    if ((i->mode & S_IFMT) == S_IFDIR) return -EISDIR;
    int r = ino_read(i, f->pos, kbuf, n);
    if (r > 0) f->pos += (u64)r;
    return r;
}

s64 file_write(struct file *f, const void *kbuf, u64 n) {
    switch (f->type) {
    case FT_TTY: return tty_write(kbuf, n);
    case FT_PIPE_W: return pipe_write(f->pipe, f, kbuf, n);
    case FT_PIPE_R: return -EBADF;
    case FT_NET: return ns_send(f->priv, kbuf, n, (f->flags & O_NONBLOCK) != 0, 0, 0, 0);
    case FT_SOCK: return f->peer ? pipe_write(f->peer->pipe, f, kbuf, n) : (send_signal(current, SIGPIPE), -EPIPE);
    case FT_EVENTFD: {
        if (n < 8) return -EINVAL;
        u64 v;
        memcpy(&v, kbuf, 8);
        f->val += v;
        wake_chan(&io_event);
        return 8;
    }
    case FT_NULL: return (s64)n;
    case FT_INODE: break;
    default: return -EINVAL;
    }
    struct inode *i = f->ino;
    switch (i->kind) {
    case IK_DEVNULL: case IK_DEVZERO: case IK_DEVRANDOM: return (s64)n;
    case IK_DEVFULL: return -ENOSPC;
    case IK_DEVTTY: return tty_write(kbuf, n);
    case IK_DEVFB: return (s64)n; /* the framebuffer is used through mmap */
    case IK_PROC: case IK_PROCDIR: return -EACCES;
    case IK_BLK: { s64 r = blk_rw(i, f->pos, (void *)kbuf, n, 1); if (r > 0) f->pos += (u64)r; return r; }
    }
    if ((i->mode & S_IFMT) == S_IFDIR) return -EISDIR;
    if (f->flags & O_APPEND) f->pos = i->size;
    s64 r = ino_write(i, f->pos, kbuf, n);
    if (r > 0) f->pos += (u64)r;
    return r;
}

int file_poll(struct file *f, int ev) {
    int r = 0;
    switch (f->type) {
    case FT_TTY: return tty_poll(ev);
    case FT_PIPE_R:
        if (pipe_avail(f->pipe)) r |= POLLIN;
        if (!f->pipe->writers) r |= POLLHUP;
        break;
    case FT_PIPE_W:
        if (f->pipe->cap - pipe_avail(f->pipe) >= 4096) r |= POLLOUT;
        if (!f->pipe->readers) r |= POLLERR;
        break;
    case FT_SOCK:
        if (f->priv && unix_is(f) && unix_pending(f)) { r |= POLLIN; break; }
        if (f->pipe && pipe_avail(f->pipe)) r |= POLLIN;
        if (!f->peer && !f->priv) r |= POLLHUP | (f->pipe && pipe_avail(f->pipe) ? 0 : POLLIN);
        else if (f->peer->pipe->cap - pipe_avail(f->peer->pipe) >= 4096) r |= POLLOUT;
        break;
    case FT_NET: return ns_poll(f->priv, ev);
    case FT_EVENTFD:
        if (f->val) r |= POLLIN;
        r |= POLLOUT;
        break;
    case FT_INODE:
        if (f->ino->kind == IK_DEVTTY) return tty_poll(ev);
        if (f->ino->kind == IK_DEVEVENT) return (evdev_poll() ? POLLIN : 0) & (ev | POLLERR | POLLHUP);
        r |= POLLIN | POLLOUT;
        break;
    default: r |= POLLIN | POLLOUT;
    }
    return r & (ev | POLLERR | POLLHUP);
}
