/* TinyKuznixOS - process, memory, signal, time, polling and misc Linux syscalls */
#include "sys.h"

char hostname[65] = "tinykuznix", domainname[65] = "(none)";
static char sleep_chan, futex_chan;
#define SBIT(s) (1ULL << ((s)-1))

/* ================= time ================= */
static void ts_put(u64 up, u64 us_total, int ns) {
    u64 v[2];
    v[0] = us_total / 1000000;
    v[1] = (us_total % 1000000) * (ns ? 1000 : 1);
    copy_to_user(up, v, 16);
}

static int clock_us(u64 id, u64 *us) {
    switch (id) {
    case 0: case 5: case 11: *us = realtime_us(); return 0;
    case 1: case 4: case 6: case 7: case 9: *us = uptime_us(); return 0;
    case 2: case 3: *us = current->utime * (1000000ULL / HZ); return 0;
    }
    return -EINVAL;
}

static s64 do_sleep(u64 us, u64 rem_ptr) {
    u64 end = uptime_us() + us;
    for (;;) {
        u64 now = uptime_us();
        if (now >= end) return 0;
        if (signal_pending(current)) {
            if (rem_ptr) {
                u64 v[2] = {(end - now) / 1000000, (end - now) % 1000000 * 1000};
                copy_to_user(rem_ptr, v, 16);
            }
            return -EINTR;
        }
        u64 ms = (end - now + 999) / 1000;
        sleep_timeout(&sleep_chan, ms > 1000 ? 1000 : ms);
    }
}

/* ================= polling ================= */
struct pollfd_k { int fd; short events, revents; };

static int poll_scan(u64 ufds, u64 n) {
    int ready = 0;
    for (u64 i = 0; i < n; i++) {
        struct pollfd_k *p = (struct pollfd_k *)(ufds + i * 8);
        p->revents = 0;
        if (p->fd < 0) continue;
        struct file *f = fd_get(p->fd);
        if (!f) { p->revents = 0x20; ready++; continue; }
        int rv = file_poll(f, p->events | 1 * 0);
        rv &= (p->events | 8 | 0x10);
        p->revents = (short)rv;
        if (rv) ready++;
    }
    return ready;
}

static s64 do_poll(u64 ufds, u64 n, s64 timeout_ms) {
    if (n > 1024) return -EINVAL;
    if (!uaccess_ok(ufds, n * 8, 1)) return -EFAULT;
    u64 end = timeout_ms < 0 ? ~0ULL : uptime_ms() + (u64)timeout_ms;
    for (;;) {
        int r = poll_scan(ufds, n);
        if (r) return r;
        if (timeout_ms == 0) return 0;
        if (signal_pending(current)) return -ERESTARTSYS;
        u64 now = uptime_ms();
        if (now >= end) return 0;
        if (timeout_ms < 0) sleep_on(&io_event);
        else sleep_timeout(&io_event, end - now);
    }
}

static s64 do_select(int nfds, u64 ur, u64 uw, u64 ue, s64 timeout_ms) {
    if (nfds < 0 || nfds > 1024) return -EINVAL;
    u64 words = ((u64)nfds + 63) / 64;
    u64 sets[3][16] = {{0}};
    u64 up[3] = {ur, uw, ue};
    for (int k = 0; k < 3; k++)
        if (up[k] && copy_from_user(sets[k], up[k], words * 8)) return -EFAULT;
    u64 end = timeout_ms < 0 ? ~0ULL : uptime_ms() + (u64)timeout_ms;
    for (;;) {
        u64 out[3][16] = {{0}};
        int cnt = 0;
        for (int fd = 0; fd < nfds; fd++) {
            u64 bit = 1ULL << (fd & 63);
            int w = fd >> 6;
            int want = ((sets[0][w] & bit) ? 1 : 0) | ((sets[1][w] & bit) ? 4 : 0) | ((sets[2][w] & bit) ? 2 : 0);
            if (!want) continue;
            struct file *f = fd_get(fd);
            if (!f) return -EBADF;
            int rv = file_poll(f, want | 8 | 0x10);
            if ((sets[0][w] & bit) && (rv & (1 | 0x10))) { out[0][w] |= bit; cnt++; }
            if ((sets[1][w] & bit) && (rv & (4 | 8))) { out[1][w] |= bit; cnt++; }
        }
        if (cnt || timeout_ms == 0 || (timeout_ms > 0 && uptime_ms() >= end)) {
            for (int k = 0; k < 3; k++)
                if (up[k]) copy_to_user(up[k], out[k], words * 8);
            return cnt;
        }
        if (signal_pending(current)) return -ERESTARTSYS;
        if (timeout_ms < 0) sleep_on(&io_event);
        else { u64 now = uptime_ms(); if (now >= end) continue; sleep_timeout(&io_event, end - now); }
    }
}

/* ---- epoll ---- */
struct epent { int fd; u32 events; u64 data; struct file *f; };
struct epoll { int n, cap; struct epent *e; };

static s64 ep_create(u64 flags) {
    struct file *f = file_new(FT_EPOLL, O_RDWR);
    if (!f) return -ENOMEM;
    f->priv = kzalloc(sizeof(struct epoll));
    if (!f->priv) { kfree(f); return -ENOMEM; }
    int fd = fd_install(f, 0, (flags & O_CLOEXEC) != 0);
    if (fd < 0) { kfree(f->priv); kfree(f); }
    return fd;
}

static s64 ep_ctl(int epfd, int op, int fd, u64 uev) {
    struct file *ef = fd_get(epfd), *tf = fd_get(fd);
    if (!ef || !tf) return -EBADF;
    if (ef->type != FT_EPOLL || ef == tf) return -EINVAL;
    struct epoll *ep = ef->priv;
    u8 ev[12] = {0};
    if (op != 2 && copy_from_user(ev, uev, 12)) return -EFAULT;
    for (int i = 0; i < ep->n; i++) {
        if (ep->e[i].fd != fd) continue;
        if (op == 1) return -EEXIST;
        if (op == 2) { ep->e[i] = ep->e[--ep->n]; return 0; }
        ep->e[i].events = *(u32 *)ev;
        ep->e[i].data = *(u64 *)(ev + 4);
        return 0;
    }
    if (op != 1) return -ENOENT;
    if (ep->n == ep->cap) {
        int nc = ep->cap ? ep->cap * 2 : 8;
        struct epent *ne = krealloc(ep->e, (u64)nc * sizeof *ne);
        if (!ne) return -ENOMEM;
        ep->e = ne;
        ep->cap = nc;
    }
    ep->e[ep->n].fd = fd;
    ep->e[ep->n].events = *(u32 *)ev;
    ep->e[ep->n].data = *(u64 *)(ev + 4);
    ep->e[ep->n].f = tf;
    ep->n++;
    return 0;
}

static s64 ep_wait(int epfd, u64 uev, int maxev, s64 timeout_ms) {
    struct file *ef = fd_get(epfd);
    if (!ef || ef->type != FT_EPOLL) return -EBADF;
    if (maxev <= 0 || maxev > 1024) return -EINVAL;
    if (!uaccess_ok(uev, (u64)maxev * 12, 1)) return -EFAULT;
    u64 end = timeout_ms < 0 ? ~0ULL : uptime_ms() + (u64)timeout_ms;
    for (;;) {
        struct epoll *ep = ef->priv;
        int cnt = 0;
        for (int i = 0; i < ep->n && cnt < maxev; i++) {
            struct file *tf = fd_get(ep->e[i].fd);
            if (!tf) continue;
            int rv = file_poll(tf, (int)(ep->e[i].events & 0x3fff));
            rv &= (int)(ep->e[i].events & 0x3fff) | 8 | 0x10;
            if (!rv) continue;
            u8 *o = (u8 *)(uev + (u64)cnt * 12);
            *(u32 *)o = (u32)rv;
            *(u64 *)(o + 4) = ep->e[i].data;
            cnt++;
            if (ep->e[i].events & (1u << 30)) ep->e[i].events = 0; /* EPOLLONESHOT */
        }
        if (cnt) return cnt;
        if (timeout_ms == 0) return 0;
        if (signal_pending(current)) return -ERESTARTSYS;
        u64 now = uptime_ms();
        if (timeout_ms >= 0 && now >= end) return 0;
        if (timeout_ms < 0) sleep_on(&io_event);
        else sleep_timeout(&io_event, end - now);
    }
}

/* ================= futex ================= */
void futex_wake_addr(struct mm *mm, u64 addr, int n) {
    for (int i = 1; i < NTASK && n > 0; i++) {
        struct task *t = &tasks[i];
        if (t->state == TS_SLEEP && t->chan == &futex_chan && t->fut_mm == mm && t->fut_addr == addr) {
            t->fut_addr = 0;
            wake_task(t);
            n--;
        }
    }
}

static s64 do_futex(u64 uaddr, int op, u32 val, u64 utime, u64 uaddr2, u32 val3) {
    int cmd = op & 127;
    struct mm *mm = current->mm;
    if (uaddr & 3) return -EINVAL;
    switch (cmd) {
    case 0: case 9: { /* WAIT, WAIT_BITSET */
        u32 cur;
        if (copy_from_user(&cur, uaddr, 4)) return -EFAULT;
        if (cur != val) return -EAGAIN;
        s64 ms = -1;
        if (utime) {
            u64 ts[2];
            if (copy_from_user(ts, utime, 16)) return -EFAULT;
            u64 us = ts[0] * 1000000 + ts[1] / 1000;
            if (cmd == 9) { /* absolute */
                u64 now;
                clock_us((op & 256) ? 0 : 1, &now);
                us = us > now ? us - now : 0;
            }
            ms = (s64)((us + 999) / 1000);
            if (ms == 0) return -ETIMEDOUT;
        }
        current->fut_addr = uaddr;
        current->fut_mm = mm;
        int to;
        if (ms < 0) { sleep_on(&futex_chan); to = 0; }
        else to = sleep_timeout(&futex_chan, (u64)ms);
        int woken = current->fut_addr == 0;
        current->fut_addr = 0;
        current->fut_mm = NULL;
        if (woken) return 0;
        if (to) return -ETIMEDOUT;
        return -ERESTARTSYS;
    }
    case 1: case 10: { /* WAKE, WAKE_BITSET */
        int n = (int)val, c = 0;
        for (int i = 1; i < NTASK && c < n; i++) {
            struct task *t = &tasks[i];
            if (t->state == TS_SLEEP && t->chan == &futex_chan && t->fut_mm == mm && t->fut_addr == uaddr) {
                t->fut_addr = 0;
                wake_task(t);
                c++;
            }
        }
        return c;
    }
    case 3: case 4: { /* REQUEUE, CMP_REQUEUE */
        if (cmd == 4) {
            u32 cur;
            if (copy_from_user(&cur, uaddr, 4)) return -EFAULT;
            if (cur != val3) return -EAGAIN;
        }
        int c = 0, moved = 0, nreq = (int)(u64)utime;
        for (int i = 1; i < NTASK; i++) {
            struct task *t = &tasks[i];
            if (t->state != TS_SLEEP || t->chan != &futex_chan || t->fut_mm != mm || t->fut_addr != uaddr) continue;
            if (c < (int)val) { t->fut_addr = 0; wake_task(t); c++; }
            else if (moved < nreq) { t->fut_addr = uaddr2; moved++; }
        }
        return c + moved;
    }
    case 5: { /* WAKE_OP */
        u32 oldv;
        if (copy_from_user(&oldv, uaddr2, 4)) return -EFAULT;
        int opn = (val3 >> 28) & 7, cmp = (val3 >> 24) & 15;
        s32 oparg = (s32)(val3 << 8) >> 20, cmparg = (s32)(val3 << 20) >> 20;
        if ((val3 >> 28) & 8) oparg = 1 << oparg;
        u32 nv = oldv;
        switch (opn) { case 0: nv = (u32)oparg; break; case 1: nv += (u32)oparg; break; case 2: nv |= (u32)oparg; break;
                       case 3: nv &= ~(u32)oparg; break; case 4: nv ^= (u32)oparg; break; }
        copy_to_user(uaddr2, &nv, 4);
        int c = 0;
        int n1 = (int)val, n2 = (int)(u64)utime;
        for (int i = 1; i < NTASK; i++) {
            struct task *t = &tasks[i];
            if (t->state != TS_SLEEP || t->chan != &futex_chan || t->fut_mm != mm) continue;
            if (t->fut_addr == uaddr && n1 > 0) { t->fut_addr = 0; wake_task(t); n1--; c++; }
        }
        int ok = 0;
        switch (cmp) { case 0: ok = (s32)oldv == cmparg; break; case 1: ok = (s32)oldv != cmparg; break;
                       case 2: ok = (s32)oldv < cmparg; break; case 3: ok = (s32)oldv <= cmparg; break;
                       case 4: ok = (s32)oldv > cmparg; break; case 5: ok = (s32)oldv >= cmparg; break; }
        if (ok)
            for (int i = 1; i < NTASK; i++) {
                struct task *t = &tasks[i];
                if (t->state == TS_SLEEP && t->chan == &futex_chan && t->fut_mm == mm && t->fut_addr == uaddr2 && n2 > 0) {
                    t->fut_addr = 0; wake_task(t); n2--; c++;
                }
            }
        return c;
    }
    case 6: case 7: case 8: case 11: case 12: case 13: return -ENOSYS; /* PI futexes: not supported */
    }
    return -ENOSYS;
}

/* ================= signals ================= */
static s64 do_sigaction(int sig, u64 uact, u64 uold, u64 sz) {
    if (sz != 8) return -EINVAL;
    if (sig < 1 || sig > NSIG) return -EINVAL;
    struct ksigaction *a = &current->sh->act[sig];
    if (uold && copy_to_user(uold, a, 32)) return -EFAULT;
    if (uact) {
        if (sig == SIGKILL || sig == SIGSTOP) return -EINVAL;
        struct ksigaction n;
        if (copy_from_user(&n, uact, 32)) return -EFAULT;
        n.mask &= ~(SBIT(SIGKILL) | SBIT(SIGSTOP));
        *a = n;
        if (n.handler == SIG_IGN || (n.handler == SIG_DFL && (sig == SIGCHLD || sig == SIGURG || sig == SIGWINCH || sig == SIGCONT)))
            current->sigpending &= ~SBIT(sig);
    }
    return 0;
}

static s64 do_sigprocmask(int how, u64 uset, u64 uold, u64 sz) {
    if (sz != 8) return -EINVAL;
    u64 old = current->sigblocked;
    if (uold && copy_to_user(uold, &old, 8)) return -EFAULT;
    if (uset) {
        u64 s;
        if (copy_from_user(&s, uset, 8)) return -EFAULT;
        s &= ~(SBIT(SIGKILL) | SBIT(SIGSTOP));
        if (how == 0) current->sigblocked |= s;
        else if (how == 1) current->sigblocked &= ~s;
        else if (how == 2) current->sigblocked = s;
        else return -EINVAL;
    }
    return 0;
}

static s64 do_kill(s64 pid, int sig) {
    if (sig < 0 || sig > NSIG) return -EINVAL;
    if (pid > 0) return kill_task_group((int)pid, sig);
    if (pid == 0) return kill_pgrp(current->pgid, sig);
    if (pid == -1) {
        int n = 0;
        for (int i = 1; i < NTASK; i++) {
            struct task *t = &tasks[i];
            if (t->state == TS_FREE || t->tgid == 1 || t->tgid == current->tgid || t->tid != t->tgid) continue;
            send_signal(t, sig);
            n++;
        }
        return n ? 0 : -ESRCH;
    }
    return kill_pgrp((int)-pid, sig);
}

static s64 do_sigtimedwait(u64 uset, u64 uinfo, u64 utimeout, u64 sz) {
    if (sz != 8) return -EINVAL;
    u64 set;
    if (copy_from_user(&set, uset, 8)) return -EFAULT;
    set &= ~(SBIT(SIGKILL) | SBIT(SIGSTOP));
    s64 ms = -1;
    if (utimeout) {
        u64 ts[2];
        if (copy_from_user(ts, utimeout, 16)) return -EFAULT;
        ms = (s64)(ts[0] * 1000 + ts[1] / 1000000);
    }
    u64 end = uptime_ms() + (u64)(ms < 0 ? 0 : ms);
    for (;;) {
        u64 hit = current->sigpending & set;
        if (hit) {
            int sig = __builtin_ctzll(hit) + 1;
            current->sigpending &= ~SBIT(sig);
            if (uinfo) {
                u8 si[128] = {0};
                *(s32 *)si = sig;
                *(s32 *)(si + 8) = -1;
                copy_to_user(uinfo, si, 128);
            }
            return sig;
        }
        if (ms == 0 || (ms > 0 && uptime_ms() >= end)) return -EAGAIN;
        if (signal_pending(current)) return -EINTR;
        u64 saved = current->sigblocked;
        current->sigblocked |= set; /* keep them pending rather than interrupting */
        if (ms < 0) sleep_on(&sleep_chan);
        else { u64 nw = uptime_ms(); sleep_timeout(&sleep_chan, nw >= end ? 1 : end - nw); }
        current->sigblocked = saved;
    }
}

/* ================= memory ================= */
static s64 do_mmap(u64 addr, u64 len, u64 prot, u64 flags, s64 fd, u64 off) {
    if (!len || (off & (PAGE - 1))) return -EINVAL;
    if (!(flags & (MAP_SHARED | MAP_PRIVATE))) return -EINVAL;
    u32 vp = (u32)(prot & 7);
    struct inode *ino = NULL;
    u64 fsz = 0;
    if (!(flags & MAP_ANON)) {
        struct file *f = fd_get((int)fd);
        if (!f) return -EBADF;
        if (f->type == FT_INODE && f->ino && f->ino->kind == IK_DEVFB) { /* /dev/fb0: map the framebuffer into the process */
            u64 out = 0, fl = (u32)flags & (MAP_FIXED | MAP_SHARED | MAP_FIXED_NOREPLACE);
            if (off + len > fb_bytes() + PAGE) return -EINVAL;
            int r = mm_map(current->mm, addr, len, vp, (u32)fl | MAP_SHARED, NULL, off, 0, &out);
            if (r) return r;
            struct vma *v = mm_find_vma(current->mm, out);
            if (v) { v->flags |= MAP_DEVFB; v->off = off; }
            return (s64)out;
        }
        if (f->type != FT_INODE || !f->ino || f->ino->kind != IK_RAM || (f->ino->mode & S_IFMT) != S_IFREG) return -ENODEV;
        if ((f->flags & O_ACCMODE) == O_WRONLY) return -EACCES;
        ino = f->ino;
        fsz = off < ino->size ? ino->size - off : 0;
    }
    u64 out = 0;
    int r = mm_map(current->mm, addr, len, vp, (u32)flags & (MAP_FIXED | MAP_PRIVATE | MAP_SHARED | MAP_ANON | MAP_FIXED_NOREPLACE), ino, off, fsz, &out);
    if (r) return r;
    return (s64)out;
}

static s64 do_mremap(u64 old, u64 oldlen, u64 newlen, u64 flags, u64 newaddr) {
    (void)newaddr;
    if (old & (PAGE - 1) || !newlen) return -EINVAL;
    oldlen = (oldlen + PAGE - 1) & ~(PAGE - 1);
    newlen = (newlen + PAGE - 1) & ~(PAGE - 1);
    struct mm *mm = current->mm;
    struct vma *v = mm_find_vma(mm, old);
    if (!v || v->end < old + oldlen) return -EFAULT;
    if (newlen == oldlen) return (s64)old;
    if (newlen < oldlen) { mm_unmap(mm, old + newlen, old + oldlen); return (s64)old; }
    /* grow in place if the address range after the mapping is free */
    struct vma *nx = mm_find_vma(mm, old + oldlen);
    int fits = !nx && old + newlen <= (old >= UHI_LO ? UMMAP_HI : ULOW_HI) && v->end == old + oldlen;
    if (fits) {
        u64 e;
        if (!mm_map(mm, old + oldlen, newlen - oldlen, v->prot, MAP_FIXED | MAP_PRIVATE | MAP_ANON, NULL, 0, 0, &e)) return (s64)old;
    }
    if (!(flags & 1)) return -ENOMEM; /* MREMAP_MAYMOVE */
    u64 nb;
    u32 prot = v->prot;
    if (mm_map(mm, 0, newlen, prot | PROT_WRITE, MAP_PRIVATE | MAP_ANON, NULL, 0, 0, &nb)) return -ENOMEM;
    memcpy((void *)nb, (void *)old, oldlen);
    mm_protect(mm, nb, nb + newlen, prot);
    mm_unmap(mm, old, old + oldlen);
    return (s64)nb;
}

/* ================= misc structures ================= */
static s64 do_uname(u64 ub) {
    char u[390];
    memset(u, 0, sizeof u);
    const char *f[6] = {TK_NAME, hostname, TK_VERSION, "#1 " TK_NAME " " TK_VERSION, "x86_64", domainname};
    for (int i = 0; i < 6; i++) memcpy(u + i * 65, f[i], strlen(f[i]));
    return copy_to_user(ub, u, sizeof u);
}

static s64 do_prlimit(int pid, u64 res, u64 unew, u64 uold) {
    (void)pid;
    u64 cur = ~0ULL, max = ~0ULL;
    if (res == 7) { cur = current->rlim_nofile; max = NFD; }
    else if (res == 3) { cur = 8ULL << 20; }
    else if (res == 4) { cur = 0; max = 0; }
    if (res > 15) return -EINVAL;
    if (uold) {
        u64 v[2] = {cur, max};
        if (copy_to_user(uold, v, 16)) return -EFAULT;
    }
    if (unew && res == 7) {
        u64 v[2];
        if (copy_from_user(v, unew, 16)) return -EFAULT;
        current->rlim_nofile = v[0] > NFD ? NFD : v[0];
    }
    return 0;
}

static s64 do_waitid(u64 idtype, u64 id, u64 uinfo, u64 options) {
    int pid = idtype == 0 ? -1 : idtype == 1 ? (int)id : idtype == 2 ? (id ? -(int)id : 0) : -1;
    if (idtype > 2 && idtype != 3) return -EINVAL;
    int st = 0, outpid = 0;
    int o = 0;
    if (options & 1) o |= 1;                  /* WNOHANG */
    if (options & 2) o |= 2;                  /* WSTOPPED -> WUNTRACED */
    if (options & 8) o |= 8;                  /* WCONTINUED */
    s64 r = do_wait_core(pid, &st, o, &outpid);
    if (r < 0) return r;
    if (uinfo) {
        u8 si[128] = {0};
        if (r > 0) {
            *(s32 *)si = SIGCHLD;
            int code = (st & 0x7f) == 0 ? 1 : (st & 0xff) == 0x7f ? 5 : (st & 0x80) ? 3 : 2;
            *(s32 *)(si + 8) = code;
            *(s32 *)(si + 16) = outpid;
            *(s32 *)(si + 24) = (st & 0x7f) == 0 ? (st >> 8) & 0xff : (st & 0xff) == 0x7f ? (st >> 8) & 0xff : st & 0x7f;
        }
        if (copy_to_user(uinfo, si, 128)) return -EFAULT;
    }
    return 0;
}

#define MAXARGS 4096
static s64 do_execve_k(int dirfd, u64 upath, u64 uargv, u64 uenvp, struct regs *r) {
    (void)dirfd;
    char path[PATH_MAX];
    s64 n = strncpy_from_user(path, upath, PATH_MAX);
    if (n < 0) return n;
    if (!n) return -ENOENT;
    char **av = kzalloc(sizeof(char *) * (MAXARGS + 1)), **ev = kzalloc(sizeof(char *) * (MAXARGS + 1));
    if (!av || !ev) { kfree(av); kfree(ev); return -ENOMEM; }
    int ac = 0, ec = 0;
    s64 rc = 0;
    u64 total = 0;
    for (int pass = 0; pass < 2 && !rc; pass++) {
        u64 vec = pass ? uenvp : uargv;
        if (!vec) continue;
        for (int i = 0; i < MAXARGS; i++) {
            u64 sp;
            if (copy_from_user(&sp, vec + (u64)i * 8, 8)) { rc = -EFAULT; break; }
            if (!sp) break;
            char *s = kmalloc(PATH_MAX * 8);
            if (!s) { rc = -ENOMEM; break; }
            s64 l = strncpy_from_user(s, sp, PATH_MAX * 8);
            if (l < 0) { kfree(s); rc = l == -ENAMETOOLONG ? -E2BIG : l; break; }
            total += (u64)l + 1;
            if (total > (1u << 20)) { kfree(s); rc = -E2BIG; break; }
            if (pass) ev[ec++] = s;
            else av[ac++] = s;
        }
    }
    if (!rc) {
        if (!ac) { av[0] = kstrdup(path); ac = 1; }
        rc = do_execve(path, ac, av, uenvp ? ec : -1, uenvp ? ev : NULL, r);
    }
    for (int i = 0; i < ac; i++) kfree(av[i]);
    for (int i = 0; i < ec; i++) kfree(ev[i]);
    kfree(av);
    kfree(ev);
    return rc;
}

static s64 do_prctl(u64 opt, u64 a2) {
    switch (opt) {
    case 15: { char nm[16]; if (strncpy_from_user(nm, a2, sizeof nm) == -EFAULT) return -EFAULT; nm[15] = 0; strncpy0(current->comm, nm, sizeof current->comm); return 0; }
    case 16: return copy_to_user(a2, current->comm, 16);
    case 1: case 4: case 36: case 38: case 8: case 22: case 40: return 0;
    case 2: { u32 z = 0; return copy_to_user(a2, &z, 4); }
    case 3: case 37: case 39: return 1;
    }
    return -EINVAL;
}

s64 proc_syscall(int nr, struct regs *r, int *ok) {
    *ok = 1;
    struct task *t = current;
    switch (nr) {
    /* ---- memory ---- */
    case 9: return do_mmap(A0, A1, A2, A3, (s64)(int)A4, A5);
    case 10: case 329: return mm_protect(t->mm, A0, A0 + A1, (u32)A2 & 7);
    case 11: if (A0 & (PAGE - 1)) return -EINVAL; return mm_unmap(t->mm, A0, A0 + A1);
    case 12: return (s64)mm_brk(t->mm, A0);
    case 25: return do_mremap(A0, A1, A2, A3, A4);
    case 28: case 440: { /* madvise */
        if (A2 == 4 || A2 == 8) mm_zap(t->mm, A0, A0 + A1); /* DONTNEED / FREE */
        return 0;
    }
    case 26: mm_sync(t->mm, A0, A0 + A1); return 0; /* msync */
    case 149: case 150: case 151: case 152: case 325: return 0; /* mlock munlock mlockall munlockall mlock2 */
    case 27: { /* mincore */
        u64 pages = (A1 + PAGE - 1) / PAGE;
        if (!uaccess_ok(A2, pages, 1)) return -EFAULT;
        memset((void *)A2, 1, pages);
        return 0;
    }
    case 216: case 237: case 238: case 239: case 256: case 279: case 450: return -ENOSYS; /* NUMA / remap_file_pages */
    /* ---- process lifetime ---- */
    case 39: return t->tgid;
    case 186: return t->tid;
    case 110: return t->ppid;
    case 57: return do_clone(SIGCHLD, 0, 0, 0, 0, r);
    case 58: return do_clone(0x100 | 0x4000 | SIGCHLD, 0, 0, 0, 0, r);
    case 56: return do_clone(A0, A1, A2, A3, A4, r);
    case 435: { /* clone3 */
        u64 ca[11] = {0};
        if (A1 < 64) return -EINVAL;
        if (copy_from_user(ca, A0, A1 > 88 ? 88 : A1)) return -EFAULT;
        u64 sp = ca[5] ? ca[5] + ca[6] : 0;
        return do_clone((ca[0] & ~0xffULL) | (ca[4] & 0xff), sp, ca[3], ca[2], ca[7], r);
    }
    case 59: return do_execve_k(AT_FDCWD, A0, A1, A2, r);
    case 322: return do_execve_k((int)A0, A1, A2, A3, r);
    case 60: do_exit((int)((A0 & 0xff) << 8)); /* fallthrough: noreturn */
    case 231: do_exit_group((int)((A0 & 0xff) << 8));
    case 61: return do_wait4((int)A0, A1, (int)A2, A3);
    case 247: return do_waitid(A0, A1, A2, A3);
    case 218: t->clear_tid = A0; return t->tid;
    case 273: return 0;
    case 274: return -ENOSYS;
    case 334: return -ENOSYS; /* rseq */
    case 202: return do_futex(A0, (int)A1, (u32)A2, A3, A4, (u32)A5);
    case 449: return -ENOSYS; /* futex_waitv */
    case 454: case 455: case 456: return -ENOSYS;
    case 24: t->state = TS_RUN; schedule(); return 0;
    case 272: return A0 == 0 ? 0 : -EPERM; /* unshare */
    case 308: return -EPERM;               /* setns */
    case 424: case 434: case 438: return -ENOSYS; /* pidfd_* */
    /* ---- ids ---- */
    case 102: return t->uid;
    case 107: return t->euid;
    case 104: return t->gid;
    case 108: return t->egid;
    case 105: t->uid = t->euid = t->suid = (u32)A0; return 0;
    case 106: t->gid = t->egid = t->sgid = (u32)A0; return 0;
    case 113: if (A0 != (u64)-1 && (u32)A0 != (u32)-1) t->uid = (u32)A0; if ((u32)A1 != (u32)-1) t->euid = (u32)A1; return 0;
    case 114: if ((u32)A0 != (u32)-1) t->gid = (u32)A0; if ((u32)A1 != (u32)-1) t->egid = (u32)A1; return 0;
    case 117: if ((u32)A0 != (u32)-1) t->uid = (u32)A0; if ((u32)A1 != (u32)-1) t->euid = (u32)A1; if ((u32)A2 != (u32)-1) t->suid = (u32)A2; return 0;
    case 119: if ((u32)A0 != (u32)-1) t->gid = (u32)A0; if ((u32)A1 != (u32)-1) t->egid = (u32)A1; if ((u32)A2 != (u32)-1) t->sgid = (u32)A2; return 0;
    case 118: { u32 v[3] = {t->uid, t->euid, t->suid}; if (copy_to_user(A0, &v[0], 4) || copy_to_user(A1, &v[1], 4) || copy_to_user(A2, &v[2], 4)) return -EFAULT; return 0; }
    case 120: { u32 v[3] = {t->gid, t->egid, t->sgid}; if (copy_to_user(A0, &v[0], 4) || copy_to_user(A1, &v[1], 4) || copy_to_user(A2, &v[2], 4)) return -EFAULT; return 0; }
    case 122: case 123: return 0;
    case 115: if (A0 == 0) return 1; { u32 g = 0; if (copy_to_user(A1, &g, 4)) return -EFAULT; } return 1;
    case 116: return 0;
    case 109: { /* setpgid */
        int pid = A0 ? (int)A0 : t->tgid, pg = A1 ? (int)A1 : pid;
        struct task *x = task_by_tid(pid);
        if (!x) return -ESRCH;
        if (x->tgid != t->tgid && x->ppid != t->tgid) return -ESRCH;
        if (x->sid != t->sid) return -EPERM;
        x->pgid = pg;
        return 0;
    }
    case 121: { struct task *x = A0 ? task_by_tid((int)A0) : t; return x ? x->pgid : -ESRCH; }
    case 111: return t->pgid;
    case 112: if (t->pgid == t->tgid && t->sid != t->tgid) return -EPERM; t->sid = t->pgid = t->tgid; return t->sid;
    case 124: { struct task *x = A0 ? task_by_tid((int)A0) : t; return x ? x->sid : -ESRCH; }
    case 125: { /* capget: pretend to hold every capability */
        u32 hdr[2];
        if (copy_from_user(hdr, A0, 8)) return -EFAULT;
        hdr[0] = 0x20080522;
        copy_to_user(A0, hdr, 8);
        if (A1) { u32 d[6] = {~0u, ~0u, ~0u, ~0u, ~0u, ~0u}; return copy_to_user(A1, d, 24); }
        return 0;
    }
    case 126: return 0;
    case 135: return 0; /* personality */
    case 140: return t->nice;
    case 141: t->nice = (int)A2; return 0;
    /* ---- signals ---- */
    case 13: return do_sigaction((int)A0, A1, A2, A3);
    case 14: return do_sigprocmask((int)A0, A1, A2, A3);
    case 127: { u64 p = t->sigpending & t->sigblocked; return copy_to_user(A0, &p, 8); }
    case 128: return do_sigtimedwait(A0, A1, A2, A3);
    case 130: { /* rt_sigsuspend */
        u64 m;
        if (A1 != 8 || copy_from_user(&m, A0, 8)) return -EINVAL;
        u64 old = t->sigblocked;
        t->sigblocked = m & ~(SBIT(SIGKILL) | SBIT(SIGSTOP));
        while (!signal_pending(t)) sleep_on(&sleep_chan);
        t->sigsaved = old;
        t->flags |= TF_SIGSUSP; /* restore the old mask after the handler returns */
        return -EINTR;
    }
    case 34: while (!signal_pending(t)) sleep_on(&sleep_chan); return -EINTR; /* pause */
    case 131: { /* sigaltstack */
        if (A1) { u64 o[3] = {t->altstack_sp, t->altstack_flags, t->altstack_size}; if (copy_to_user(A1, o, 24)) return -EFAULT; }
        if (A0) {
            u64 n[3];
            if (copy_from_user(n, A0, 24)) return -EFAULT;
            if (n[1] & 2) { t->altstack_sp = t->altstack_size = 0; t->altstack_flags = 2; }
            else { if (n[2] < 2048) return -ENOMEM; t->altstack_sp = n[0]; t->altstack_size = n[2]; t->altstack_flags = 0; }
        }
        return 0;
    }
    case 62: return do_kill((s64)A0, (int)A1);
    case 200: { struct task *x = task_by_tid((int)A0); return x ? send_signal(x, (int)A1) : -ESRCH; }
    case 234: { struct task *x = task_by_tid((int)A1); return x && x->tgid == (int)A0 ? send_signal(x, (int)A2) : -ESRCH; }
    case 129: return do_kill((s64)A0, (int)A1);
    case 297: { struct task *x = task_by_tid((int)A1); return x ? send_signal(x, (int)A2) : -ESRCH; }
    case 37: { /* alarm */
        u64 now = uptime_ms(), old = t->alarm_at > now ? (t->alarm_at - now + 999) / 1000 : 0;
        t->alarm_at = A0 ? now + A0 * 1000 : 0;
        t->itimer_interval = 0;
        return (s64)old;
    }
    case 38: { /* setitimer */
        if (A0 != 0) return -EINVAL;
        u64 now = uptime_ms();
        if (A2) {
            u64 o[4] = {t->itimer_interval / 1000, t->itimer_interval % 1000 * 1000, 0, 0};
            if (t->alarm_at > now) { o[2] = (t->alarm_at - now) / 1000; o[3] = (t->alarm_at - now) % 1000 * 1000; }
            if (copy_to_user(A2, o, 32)) return -EFAULT;
        }
        if (A1) {
            u64 n[4];
            if (copy_from_user(n, A1, 32)) return -EFAULT;
            t->itimer_interval = n[0] * 1000 + n[1] / 1000;
            u64 first = n[2] * 1000 + n[3] / 1000;
            t->alarm_at = (n[2] || n[3]) ? now + (first ? first : 1) : 0;
        }
        return 0;
    }
    case 36: {
        u64 now = uptime_ms();
        u64 o[4] = {t->itimer_interval / 1000, t->itimer_interval % 1000 * 1000, 0, 0};
        if (A0 == 0 && t->alarm_at > now) { o[2] = (t->alarm_at - now) / 1000; o[3] = (t->alarm_at - now) % 1000 * 1000; }
        return copy_to_user(A1, o, 32);
    }
    /* ---- time ---- */
    case 35: { u64 ts[2]; if (copy_from_user(ts, A0, 16)) return -EFAULT; return do_sleep(ts[0] * 1000000 + ts[1] / 1000, A1); }
    case 230: {
        u64 ts[2], us;
        if (copy_from_user(ts, A2, 16)) return -EFAULT;
        u64 want = ts[0] * 1000000 + ts[1] / 1000;
        if (A1 & 1) {
            u64 now;
            if (clock_us(A0, &now)) return -EINVAL;
            want = want > now ? want - now : 0;
        }
        us = want;
        return do_sleep(us, (A1 & 1) ? 0 : A3);
    }
    case 96: { /* gettimeofday */
        if (A0) ts_put(A0, realtime_us(), 0);
        if (A1) { u32 z[2] = {0, 0}; copy_to_user(A1, z, 8); }
        return 0;
    }
    case 201: { u64 s = realtime_sec(); if (A0 && copy_to_user(A0, &s, 8)) return -EFAULT; return (s64)s; }
    case 228: { u64 us; if (clock_us(A0, &us)) return -EINVAL; ts_put(A1, us, 1); return 0; }
    case 229: { u64 us; if (clock_us(A0, &us)) return -EINVAL; if (A1) { u64 v[2] = {0, 1000}; copy_to_user(A1, v, 16); } return 0; }
    case 227: { u64 ts[2]; if (A0 != 0) return -EINVAL; if (copy_from_user(ts, A1, 16)) return -EFAULT; set_realtime(ts[0]); return 0; }
    case 164: { u64 tv[2]; if (!A0) return 0; if (copy_from_user(tv, A0, 16)) return -EFAULT; set_realtime(tv[0]); return 0; }
    case 159: case 305: { u8 z[208] = {0}; if (A0) copy_to_user(A0, z, 8); return 0; } /* adjtimex */
    case 100: { /* times */
        u64 tm[4] = {t->utime, t->stime, 0, 0};
        if (A0 && copy_to_user(A0, tm, 32)) return -EFAULT;
        return (s64)(uptime_ms() / (1000 / HZ));
    }
    case 98: { /* getrusage */
        u64 ru[18] = {0};
        u64 us = t->utime * (1000000ULL / HZ);
        ru[0] = us / 1000000; ru[1] = us % 1000000;
        ru[4] = t->mm ? t->mm->rss * 4 : 0;
        return copy_to_user(A1, ru, sizeof ru);
    }
    /* ---- polling ---- */
    case 7: return do_poll(A0, A1, (s32)A2);
    case 271: { /* ppoll */
        s64 ms = -1;
        if (A2) { u64 ts[2]; if (copy_from_user(ts, A2, 16)) return -EFAULT; ms = (s64)(ts[0] * 1000 + (ts[1] + 999999) / 1000000); }
        return do_poll(A0, A1, ms);
    }
    case 23: { /* select */
        s64 ms = -1;
        if (A4) { u64 tv[2]; if (copy_from_user(tv, A4, 16)) return -EFAULT; ms = (s64)(tv[0] * 1000 + tv[1] / 1000); }
        return do_select((int)A0, A1, A2, A3, ms);
    }
    case 270: { /* pselect6 */
        s64 ms = -1;
        if (A4) { u64 ts[2]; if (copy_from_user(ts, A4, 16)) return -EFAULT; ms = (s64)(ts[0] * 1000 + (ts[1] + 999999) / 1000000); }
        return do_select((int)A0, A1, A2, A3, ms);
    }
    case 213: return ep_create(0);
    case 291: return ep_create(A0);
    case 233: return ep_ctl((int)A0, (int)A1, (int)A2, A3);
    case 232: case 281: return ep_wait((int)A0, A1, (int)A2, (s32)A3);
    case 441: { /* epoll_pwait2 */
        s64 ms = -1;
        if (A3) { u64 ts[2]; if (copy_from_user(ts, A3, 16)) return -EFAULT; ms = (s64)(ts[0] * 1000 + ts[1] / 1000000); }
        return ep_wait((int)A0, A1, (int)A2, ms);
    }
    case 214: case 215: return -ENOSYS;
    case 282: case 289: case 283: case 286: case 287: return -ENOSYS; /* signalfd / timerfd */
    /* ---- system info ---- */
    case 63: return do_uname(A0);
    case 99: {
        u64 s[14] = {0};
        s[0] = uptime_ms() / 1000;
        s[4] = mem_total_bytes();
        s[5] = mem_free_bytes();
        ((u16 *)s)[40] = (u16)task_count();
        ((u32 *)s)[26] = 1;
        return copy_to_user(A0, s, 112);
    }
    case 170: { s64 n = strncpy_from_user(hostname, A0, 64); if (n < 0) { hostname[0] = 0; return n; } return 0; }
    case 171: { s64 n = strncpy_from_user(domainname, A0, 64); if (n < 0) { domainname[0] = 0; return n; } return 0; }
    case 97: return do_prlimit(0, A0, 0, A1);
    case 160: return do_prlimit(0, A0, A1, 0);
    case 302: return do_prlimit((int)A0, A1, A2, A3);
    case 157: return do_prctl(A0, A1);
    case 158: /* arch_prctl */
        if (A0 == 0x1002) { t->fsbase = A1; wrmsr(0xC0000100, A1); return 0; }
        if (A0 == 0x1003) { u64 v = rdmsr(0xC0000100); return copy_to_user(A1, &v, 8); }
        if (A0 == 0x1001 || A0 == 0x1004) { u64 z = 0; return A0 == 0x1004 ? copy_to_user(A1, &z, 8) : 0; }
        return -EINVAL;
    case 318: { /* getrandom */
        if (!uaccess_ok(A0, A1, 1)) return -EFAULT;
        for (u64 i = 0; i < A1; i++) ((u8 *)A0)[i] = (u8)(tk_rand() >> 24);
        return (s64)A1;
    }
    case 169: { /* reboot */
        u64 cmd = A2 & 0xffffffff;
        blk_flush_all();
        if (cmd == 0x4321FEDC || cmd == 0xCDEF0123) tk_poweroff(0);
        if (cmd == 0x01234567) tk_poweroff(1);
        return 0;
    }
    case 103: { /* syslog / klogctl */
        if (A0 == 10) return 65536;
        return 0;
    }
    case 309: { u32 z[2] = {0, 0}; if (A0) copy_to_user(A0, &z[0], 4); if (A1) copy_to_user(A1, &z[1], 4); return 0; }
    case 142: case 144: case 203: return 0;
    case 143: { u32 z = 0; return copy_to_user(A1, &z, 4); }
    case 145: return 0;
    case 146: return A0 == 1 || A0 == 2 ? 99 : 0;
    case 147: return A0 == 1 || A0 == 2 ? 1 : 0;
    case 148: { u64 v[2] = {0, 10000000}; return copy_to_user(A1, v, 16); }
    case 204: { u64 m = 1; if (A1 < 8) return -EINVAL; if (copy_to_user(A2, &m, 8)) return -EFAULT; return 8; }
    case 314: return 0;
    case 315: { u32 v[12] = {0}; v[0] = 48; return copy_to_user(A1, v, A2 < 48 ? A2 : 48); }
    case 251: return 0;
    case 252: return 0;
    case 324: return 0; /* membarrier */
    case 205: case 211: case 154: return -ENOSYS; /* set/get_thread_area, modify_ldt */
    case 172: case 173: return -EPERM;           /* iopl ioperm */
    case 101: return -EPERM;                      /* ptrace */
    case 153: return 0;                           /* vhangup */
    case 163: return -EPERM;                      /* acct */
    case 175: case 176: case 313: case 246: case 320: return -EPERM; /* module/kexec */
    case 174: case 177: case 178: case 180: case 181: case 182: case 183: case 184: case 185: case 236: case 156:
    case 212: return -ENOSYS;                     /* obsolete */
    case 219: return -EINTR;                      /* restart_syscall */
    case 317: case 321: case 323: case 298: case 444: case 445: case 446: case 447: return -ENOSYS; /* seccomp bpf userfaultfd perf landlock */
    case 425: case 426: case 427: return -ENOSYS; /* io_uring */
    case 206: case 207: case 208: case 209: case 210: case 333: return -ENOSYS; /* aio */
    case 248: case 249: case 250: return -ENOSYS; /* keyrings */
    case 240: case 241: case 242: case 243: case 244: case 245: return -ENOSYS; /* posix mq */
    case 222: case 223: case 224: case 225: case 226: return -ENOSYS; /* posix timers */
    case 310: case 311: case 312: return -ENOSYS;
    case 330: case 331: return -ENOSYS; /* pkeys */
    case 448: case 451: case 453: case 457: case 458: case 459: case 460: case 461: case 462: return -ENOSYS;
    }
    *ok = 0;
    return 0;
}
