/* TinyKuznixOS - BSD socket syscalls (AF_INET: TCP, UDP, ICMP ping sockets) */
#include "net.h"
#include "../core/sys.h"

struct sockaddr_in_k { u16 family; u16 port; u32 addr; u8 zero[8]; };
#define AF_INET 2
#define SOCK_NONBLOCK_ 04000
#define SOCK_CLOEXEC_ 02000000
#ifndef ESOCKTNOSUPPORT
#define ESOCKTNOSUPPORT 94
#endif
#ifndef ENOPROTOOPT
#define ENOPROTOOPT 92
#endif
#ifndef EOPNOTSUPP
#define EOPNOTSUPP 95
#endif

static struct nsock *fd_sock(int fd, struct file **fp) {
    struct file *f = fd_get(fd);
    if (!f) return NULL;
    *fp = f;
    return f->type == FT_NET ? (struct nsock *)f->priv : NULL;
}
static int new_sock_fd(struct nsock *s, int nonblock, int cloexec) {
    struct file *f = file_new(FT_NET, O_RDWR | (nonblock ? O_NONBLOCK : 0));
    if (!f) { ns_close(s); return -ENOMEM; }
    f->priv = s;
    int fd = fd_install(f, 0, cloexec);
    if (fd < 0) file_put(f);
    return fd;
}
static int get_addr(u64 uaddr, u64 len, u32 *ip, u16 *port) {
    struct sockaddr_in_k a;
    if (len < 8) return -EINVAL;
    if (copy_from_user(&a, uaddr, len < sizeof a ? len : sizeof a)) return -EFAULT;
    if (a.family != AF_INET) return -EAFNOSUPPORT;
    *ip = a.addr; *port = ntohs(a.port);
    return 0;
}
static s64 put_addr(u64 uaddr, u64 ulen, u32 ip, u16 port) {
    if (!uaddr || !ulen) return 0;
    struct sockaddr_in_k a;
    memset(&a, 0, sizeof a);
    a.family = AF_INET; a.port = htons(port); a.addr = ip;
    u32 have;
    if (copy_from_user(&have, ulen, 4)) return -EFAULT;
    u32 n = have < sizeof a ? have : (u32)sizeof a;
    if (copy_to_user(uaddr, &a, n)) return -EFAULT;
    have = sizeof a;
    return copy_to_user(ulen, &have, 4);
}

static s64 do_socket(u64 domain, u64 type, u64 proto) {
    int t = (int)(type & 0xF);
    int nb = (type & SOCK_NONBLOCK_) != 0, cl = (type & SOCK_CLOEXEC_) != 0;
    if (domain == 1) return unix_socket(type, nb, cl);
    if (domain != AF_INET) return -EAFNOSUPPORT;
    int nt;
    if (t == 1) { nt = NS_STREAM; if (proto != 0 && proto != 6) return -EPROTONOSUPPORT; proto = 6; }
    else if (t == 2) { nt = NS_DGRAM; if (proto != 0 && proto != 17 && proto != 1) return -EPROTONOSUPPORT; if (!proto) proto = 17; }
    else if (t == 3) { if (proto != 1) return -EPROTONOSUPPORT; nt = NS_RAW; }
    else return -ESOCKTNOSUPPORT;
    struct nsock *s = ns_alloc(nt, (int)proto);
    if (!s) return -ENOMEM;
    return new_sock_fd(s, nb, cl);
}

static s64 do_sendto(int fd, u64 ubuf, u64 len, int flags, u64 uaddr, u64 alen) {
    struct file *f;
    struct nsock *s = fd_sock(fd, &f);
    if (!f) return -EBADF;
    if (!s) return f->type == FT_SOCK ? file_write(f, (void *)ubuf, len) : -ENOTSOCK;
    u32 ip = 0; u16 port = 0; int have = 0;
    if (uaddr) { int r = get_addr(uaddr, alen, &ip, &port); if (r) return r; have = 1; }
    if (len > (1u << 20)) len = 1u << 20;
    u8 *k = kmalloc(len ? len : 1);
    if (!k) return -ENOMEM;
    if (copy_from_user(k, ubuf, len)) { kfree(k); return -EFAULT; }
    s64 r = ns_send(s, k, len, (f->flags & O_NONBLOCK) || (flags & 0x40), ip, port, have);
    kfree(k);
    return r;
}
static s64 do_recvfrom(int fd, u64 ubuf, u64 len, int flags, u64 uaddr, u64 ualen) {
    struct file *f;
    struct nsock *s = fd_sock(fd, &f);
    if (!f) return -EBADF;
    if (!s) {
        if (f->type != FT_SOCK) return -ENOTSOCK;
        if (len > 65536) len = 65536;
        u8 *k = kmalloc(len);
        if (!k) return -ENOMEM;
        s64 r = file_read(f, k, len);
        if (r > 0 && copy_to_user(ubuf, k, (u64)r)) r = -EFAULT;
        kfree(k);
        return r;
    }
    if (len > (1u << 20)) len = 1u << 20;
    u8 *k = kmalloc(len ? len : 1);
    if (!k) return -ENOMEM;
    u32 ip = 0; u16 port = 0;
    s64 r = ns_recv(s, k, len, (f->flags & O_NONBLOCK) || (flags & 0x40), &ip, &port, (flags & 2) != 0);
    if (r >= 0) {
        if (r > 0 && copy_to_user(ubuf, k, (u64)r)) r = -EFAULT;
        else if (uaddr) put_addr(uaddr, ualen, ip, port);
    }
    kfree(k);
    return r;
}
struct iovec_k { u64 base, len; };
struct msghdr_k { u64 name; u32 namelen, pad; u64 iov, iovlen, control, controllen; u32 flags, pad2; };
static s64 do_sendmsg(int fd, u64 umsg, int flags) {
    struct msghdr_k m;
    if (copy_from_user(&m, umsg, sizeof m)) return -EFAULT;
    if (m.iovlen > 16) return -EMSGSIZE;
    u64 total = 0;
    struct iovec_k iov[16];
    if (copy_from_user(iov, m.iov, m.iovlen * sizeof(struct iovec_k))) return -EFAULT;
    for (u64 i = 0; i < m.iovlen; i++) total += iov[i].len;
    if (total > (1u << 20)) return -EMSGSIZE;
    u8 *k = kmalloc(total ? total : 1);
    if (!k) return -ENOMEM;
    u64 o = 0;
    for (u64 i = 0; i < m.iovlen; i++) { if (iov[i].len && copy_from_user(k + o, iov[i].base, iov[i].len)) { kfree(k); return -EFAULT; } o += iov[i].len; }
    struct file *f;
    struct nsock *s = fd_sock(fd, &f);
    s64 r;
    if (!f) r = -EBADF;
    else if (!s) r = f->type == FT_SOCK ? file_write(f, k, total) : -ENOTSOCK;
    else {
        u32 ip = 0; u16 port = 0; int have = 0;
        r = 0;
        if (m.name) { r = get_addr(m.name, m.namelen, &ip, &port); have = 1; }
        if (!r) r = ns_send(s, k, total, (f->flags & O_NONBLOCK) || (flags & 0x40), ip, port, have);
    }
    kfree(k);
    return r;
}
static s64 do_recvmsg(int fd, u64 umsg, int flags) {
    struct msghdr_k m;
    if (copy_from_user(&m, umsg, sizeof m)) return -EFAULT;
    if (m.iovlen > 16) return -EMSGSIZE;
    struct iovec_k iov[16];
    if (copy_from_user(iov, m.iov, m.iovlen * sizeof(struct iovec_k))) return -EFAULT;
    u64 total = 0;
    for (u64 i = 0; i < m.iovlen; i++) total += iov[i].len;
    if (total > (1u << 20)) total = 1u << 20;
    struct file *f;
    struct nsock *s = fd_sock(fd, &f);
    if (!f) return -EBADF;
    u8 *k = kmalloc(total ? total : 1);
    if (!k) return -ENOMEM;
    s64 r;
    u32 ip = 0; u16 port = 0;
    if (!s) r = f->type == FT_SOCK ? file_read(f, k, total) : -ENOTSOCK;
    else r = ns_recv(s, k, total, (f->flags & O_NONBLOCK) || (flags & 0x40), &ip, &port, (flags & 2) != 0);
    if (r > 0) {
        u64 o = 0;
        for (u64 i = 0; i < m.iovlen && o < (u64)r; i++) {
            u64 c = iov[i].len < (u64)r - o ? iov[i].len : (u64)r - o;
            if (copy_to_user(iov[i].base, k + o, c)) { r = -EFAULT; break; }
            o += c;
        }
    }
    if (r >= 0 && s && m.name && m.namelen >= 16) {
        struct sockaddr_in_k a; memset(&a, 0, sizeof a); a.family = AF_INET; a.port = htons(port); a.addr = ip;
        copy_to_user(m.name, &a, sizeof a);
        u32 nl = sizeof a;
        copy_to_user(umsg + 8, &nl, 4);
    }
    u32 z = 0;
    copy_to_user(umsg + 48, &z, 4); /* msg_flags */
    z = 0;
    copy_to_user(umsg + 40, &z, 8); /* msg_controllen */
    kfree(k);
    return r;
}

s64 sock_syscall(int nr, struct regs *r) {
    struct file *f = NULL;
    struct nsock *s;
    switch (nr) {
    case 41: return do_socket(A0, A1, A2);
    case 44: return do_sendto((int)A0, A1, A2, (int)A3, A4, A5);
    case 45: return do_recvfrom((int)A0, A1, A2, (int)A3, A4, A5);
    case 46: return do_sendmsg((int)A0, A1, (int)A2);
    case 47: return do_recvmsg((int)A0, A1, (int)A2);
    case 299: case 307: { /* recvmmsg / sendmmsg: one message at a time (a recvmmsg returns after the first message that arrives) */
        u32 vl = (u32)A2 > 64 ? 64 : (u32)A2; s64 n = 0;
        for (u32 i = 0; i < vl; i++) {
            s64 rv = nr == 307 ? do_sendmsg((int)A0, A1 + (u64)i * 64, (int)A3) : do_recvmsg((int)A0, A1 + (u64)i * 64, (int)A3 | (n ? 0x40 : 0));
            if (rv < 0) return n ? n : rv;
            u32 l = (u32)rv;
            if (copy_to_user(A1 + (u64)i * 64 + 56, &l, 4)) return n ? n : -EFAULT;
            n++;
            if (nr == 299 && rv == 0) break;
        }
        return n;
    }
    }
    s = fd_sock((int)A0, &f);
    if (!f) return -EBADF;
    if (!s && f->type == FT_SOCK && f->priv) { /* AF_UNIX */
        switch (nr) {
        case 49: return unix_bind(f, A1, A2);
        case 50: return unix_listen(f);
        case 42: return unix_connect(f, A1, A2);
        case 43: case 288: return unix_accept(f, nr == 288 ? (int)A3 : 0, NULL);
        case 51: return unix_name(f, A1, A2, 0);
        case 52: return unix_name(f, A1, A2, 1);
        case 55: { u32 v = 0, l = 4; u8 cred[12] = {0}; if (A1 == 1 && A2 == 17) { cred[0] = 1; if (A3 && copy_to_user(A3, cred, 12)) return -EFAULT; l = 12; } else if (A3 && copy_to_user(A3, &v, 4)) return -EFAULT; return A4 ? copy_to_user(A4, &l, 4) : 0; }
        case 48: case 54: return 0;
        }
    }
    if (!s) {
        if (f->type == FT_SOCK && (nr == 48 || nr == 54 || nr == 55)) return nr == 55 ? -ENOPROTOOPT : 0;
        return f->type == FT_SOCK ? -EOPNOTSUPP : -ENOTSOCK;
    }
    switch (nr) {
    case 42: { u32 ip; u16 port; int e = get_addr(A1, A2, &ip, &port); if (e) return e; return ns_connect(s, ip, port, (f->flags & O_NONBLOCK) != 0); }
    case 49: { u32 ip; u16 port; int e = get_addr(A1, A2, &ip, &port); if (e) return e; return ns_bind(s, ip, port); }
    case 50: return ns_listen(s, (int)A1);
    case 43: case 288: {
        int err = 0;
        struct nsock *c = ns_accept(s, (f->flags & O_NONBLOCK) != 0, &err);
        if (!c) return err;
        if (A1) put_addr(A1, A2, c->rip, c->rport);
        return new_sock_fd(c, nr == 288 && (A3 & SOCK_NONBLOCK_), nr == 288 && (A3 & SOCK_CLOEXEC_));
    }
    case 48: ns_shutdown(s, (int)A1); return 0;
    case 51: return put_addr(A1, A2, s->lip ? s->lip : (s->st != TCP_CLOSED || s->bound ? g_net.ip : 0), s->lport);
    case 52: if (!s->connected) return -ENOTCONN; return put_addr(A1, A2, s->rip, s->rport);
    case 54: return 0; /* SO_REUSEADDR, TCP_NODELAY, SO_RCVBUF ... are accepted and ignored */
    case 55: {
        u32 v = 0, lvl = (u32)A1, opt = (u32)A2;
        if (lvl == 1) {
            if (opt == 4) { v = (u32)s->err; s->err = 0; }
            else if (opt == 3) v = (u32)(s->type == NS_STREAM ? 1 : s->type == NS_DGRAM ? 2 : 3);
            else if (opt == 7 || opt == 8) v = 65536;
            else if (opt == 38) v = (u32)(s->proto);
        }
        if (A3 && copy_to_user(A3, &v, 4)) return -EFAULT;
        u32 l = 4;
        return A4 ? copy_to_user(A4, &l, 4) : 0;
    }
    }
    return -ENOSYS;
}
