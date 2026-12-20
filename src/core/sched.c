/* TinyKuznixOS - tasks, scheduler, signals, fork/clone/exit/wait/execve
 *
 * Single CPU. The kernel itself is never preempted (interrupts are off while in kernel mode); the LAPIC tick only
 * preempts user code. Blocking operations sleep on a channel and are woken explicitly (or by a timeout/signal). */
#include "../tk.h"

#define KSTACK 32768
struct task tasks[NTASK];
struct task *current;
char io_event, child_event;
static int next_tid = 1;
int g_respawn_init;
int g_strace; /* tk.conf strace=1: log every syscall to the serial console */
extern void tk_iret_user(struct exc_regs *r);

/* ---------------- helpers ---------------- */
struct task *task_by_tid(int tid) {
    for (int i = 1; i < NTASK; i++)
        if (tasks[i].state != TS_FREE && tasks[i].tid == tid) return &tasks[i];
    return NULL;
}
int task_count(void) {
    int n = 0;
    for (int i = 1; i < NTASK; i++) n += tasks[i].state != TS_FREE;
    return n;
}
static void fs_put(struct fsctx *f) {
    if (f && --f->refs == 0) {
        if (f->cwd) iput(f->cwd);
        kfree(f);
    }
}
static void sh_put(struct sighand *s) {
    if (s && --s->refs == 0) kfree(s);
}

void task_set_name(struct task *t, const char *path) {
    const char *b = strrchr(path, '/');
    b = b ? b + 1 : path;
    strncpy0(t->comm, b, sizeof t->comm);
    strncpy0(t->exe, path, sizeof t->exe);
}

int stat_task_state(struct task *t) {
    switch (t->state) {
    case TS_RUN: return 'R';
    case TS_SLEEP: return 'S';
    case TS_STOP: return 'T';
    case TS_ZOMBIE: return 'Z';
    }
    return '?';
}

/* ---------------- signals ---------------- */
#define SBIT(s) (1ULL << ((s)-1))
#define UNBLOCKABLE (SBIT(SIGKILL) | SBIT(SIGSTOP))

static int sig_default(int sig) { /* 0 terminate, 1 core, 2 ignore, 3 stop, 4 continue */
    switch (sig) {
    case SIGQUIT: case SIGILL: case SIGTRAP: case SIGABRT: case SIGBUS: case SIGFPE: case SIGSEGV: case SIGSYS:
    case 24: case 25: return 1;
    case SIGCHLD: case SIGURG: case SIGWINCH: return 2;
    case SIGSTOP: case SIGTSTP: case SIGTTIN: case SIGTTOU: return 3;
    case SIGCONT: return 4;
    }
    return 0;
}

int signal_pending(struct task *t) { return (t->sigpending & (~t->sigblocked | UNBLOCKABLE)) != 0; }

void wake_task(struct task *t) {
    if (t->state == TS_SLEEP) {
        t->state = TS_RUN;
        t->chan = NULL;
    }
}

int send_signal(struct task *t, int sig) {
    if (!t || t->state == TS_ZOMBIE || t->state == TS_FREE) return -ESRCH;
    if (sig == 0) return 0;
    if (sig < 0 || sig > NSIG) return -EINVAL;
    u64 bit = SBIT(sig);
    if (sig == SIGCONT) {
        t->sigpending &= ~(SBIT(SIGSTOP) | SBIT(SIGTSTP) | SBIT(SIGTTIN) | SBIT(SIGTTOU));
        if (t->state == TS_STOP) {
            t->state = TS_RUN;
            t->cont_reported = 0;
            t->stop_sig = 0;
            wake_chan(&child_event);
        }
    } else if (sig_default(sig) == 3) {
        t->sigpending &= ~SBIT(SIGCONT);
    }
    struct ksigaction *a = &t->sh->act[sig];
    if (sig != SIGKILL && sig != SIGSTOP) {
        if (a->handler == SIG_IGN) return 0;
        if (a->handler == SIG_DFL && sig_default(sig) == 2) return 0;
        if (a->handler == SIG_DFL && sig == SIGCONT) return 0;
    }
    t->sigpending |= bit;
    if (sig == SIGKILL && t->state == TS_STOP) t->state = TS_RUN;
    if (t->state == TS_SLEEP && (sig == SIGKILL || !(t->sigblocked & bit))) wake_task(t);
    return 0;
}

int kill_task_group(int tgid, int sig) {
    struct task *t = task_by_tid(tgid);
    if (!t) return -ESRCH;
    if (t->tid != t->tgid) t = task_by_tid(t->tgid);
    if (!t) return -ESRCH;
    if (!(t->sigblocked & SBIT(sig)) || sig == SIGKILL) return send_signal(t, sig);
    for (int i = 1; i < NTASK; i++) /* leader blocks it: try another thread of the group */
        if (tasks[i].state != TS_FREE && tasks[i].tgid == tgid && !(tasks[i].sigblocked & SBIT(sig)))
            return send_signal(&tasks[i], sig);
    return send_signal(t, sig);
}

int kill_pgrp(int pgrp, int sig) {
    int found = 0;
    for (int i = 1; i < NTASK; i++) {
        struct task *t = &tasks[i];
        if (t->state == TS_FREE || t->tid != t->tgid || t->pgid != pgrp || t->state == TS_ZOMBIE) continue;
        send_signal(t, sig);
        found = 1;
    }
    return found ? 0 : -ESRCH;
}

/* Linux x86_64 rt_sigframe */
struct ucontext_k {
    u64 uc_flags, uc_link;
    u64 ss_sp;
    s32 ss_flags, pad;
    u64 ss_size;
    u64 gregs[23];
    u64 fpstate;
    u64 reserved[8];
    u64 uc_sigmask;
};
struct rtframe {
    u64 pretcode;
    struct ucontext_k uc;
    u8 info[128];
};
enum { G_R8, G_R9, G_R10, G_R11, G_R12, G_R13, G_R14, G_R15, G_RDI, G_RSI, G_RBP, G_RBX, G_RDX, G_RAX, G_RCX, G_RSP,
       G_RIP, G_EFL, G_CSGSFS, G_ERR, G_TRAPNO, G_OLDMASK, G_CR2 };

static void kill_self_by_signal(int sig) {
    klog("\n[pid %d %s] killed by signal %d\n", current->tid, current->comm, sig);
    do_exit_group(sig | (sig_default(sig) == 1 ? 0x80 : 0));
}

static int setup_frame(struct exc_regs *er, int sig, struct ksigaction *a) {
    struct task *t = current;
    u8 fx[512] __attribute__((aligned(16)));
    fxs_save(fx);
    u64 sp = er->rsp - 128;
    if ((a->flags & SA_ONSTACK) && t->altstack_size && !(t->altstack_flags & 2) &&
        !(er->rsp >= t->altstack_sp && er->rsp < t->altstack_sp + t->altstack_size))
        sp = t->altstack_sp + t->altstack_size;
    sp -= 512;
    sp &= ~15ULL;
    u64 fxp = sp;
    sp -= sizeof(struct rtframe);
    sp &= ~15ULL;
    sp -= 8;
    u64 fr = sp;
    struct rtframe f;
    memset(&f, 0, sizeof f);
    if (!(a->flags & SA_RESTORER)) return -1;
    f.pretcode = a->restorer;
    f.uc.ss_sp = t->altstack_sp;
    f.uc.ss_size = t->altstack_size;
    f.uc.ss_flags = (s32)t->altstack_flags;
    u64 *g = f.uc.gregs;
    g[G_R8] = er->r8; g[G_R9] = er->r9; g[G_R10] = er->r10; g[G_R11] = er->r11;
    g[G_R12] = er->r12; g[G_R13] = er->r13; g[G_R14] = er->r14; g[G_R15] = er->r15;
    g[G_RDI] = er->rdi; g[G_RSI] = er->rsi; g[G_RBP] = er->rbp; g[G_RBX] = er->rbx;
    g[G_RDX] = er->rdx; g[G_RAX] = er->rax; g[G_RCX] = er->rcx; g[G_RSP] = er->rsp;
    g[G_RIP] = er->rip; g[G_EFL] = er->rflags; g[G_CSGSFS] = 0x33;
    f.uc.fpstate = fxp;
    f.uc.uc_sigmask = (t->flags & TF_SIGSUSP) ? t->sigsaved : t->sigblocked;
    t->flags &= ~TF_SIGSUSP;
    *(s32 *)f.info = sig;
    *(s32 *)(f.info + 8) = 0x80; /* SI_KERNEL */
    *(s32 *)(f.info + 16) = 0;
    if (copy_to_user(fr, &f, sizeof f) || copy_to_user(fxp, fx, 512)) return -1;
    er->rip = a->handler;
    er->rsp = fr;
    er->rdi = (u64)sig;
    er->rsi = fr + (u64)((u8 *)&f.info - (u8 *)&f);
    er->rdx = fr + (u64)((u8 *)&f.uc - (u8 *)&f);
    er->rax = 0;
    er->rflags = (er->rflags & ~0x500ULL) | 0x202; /* clear DF/TF */
    return 0;
}

/* Deliver at most one pending signal to the interrupted user context er. Returns 1 if the context was redirected
 * to a handler. from_syscall != 0: er is a syscall return frame (rax may be -ERESTARTSYS). */
static int deliver_signals(struct exc_regs *er, int from_syscall) {
    struct task *t = current;
    int restart = from_syscall && (s64)er->rax == -ERESTARTSYS;
    for (;;) {
        u64 avail = t->sigpending & (~t->sigblocked | UNBLOCKABLE);
        if (!avail) break;
        int sig = __builtin_ctzll(avail) + 1;
        t->sigpending &= ~SBIT(sig);
        struct ksigaction *a = &t->sh->act[sig];
        if (a->handler == SIG_IGN && sig != SIGKILL && sig != SIGSTOP) continue;
        if (a->handler == SIG_DFL || sig == SIGKILL || sig == SIGSTOP) {
            int d = sig_default(sig);
            if (sig == SIGKILL) d = 0;
            if (d == 2 || d == 4) continue;
            if (d == 3) {
                if (t->tgid == 1 && t->tid == 1) continue; /* init is never stopped */
                t->stop_sig = sig;
                t->stop_reported = 0;
                t->state = TS_STOP;
                struct task *par = task_by_tid(t->ppid);
                if (par && !(par->sh->act[SIGCHLD].flags & SA_NOCLDSTOP)) send_signal(par, SIGCHLD);
                wake_chan(&child_event);
                schedule();
                continue;
            }
            kill_self_by_signal(sig);
        }
        /* user handler */
        struct ksigaction act = *a;
        if (restart) {
            if (act.flags & SA_RESTART) { er->rax = (u64)t->sys_nr; er->rip -= 2; }
            else er->rax = (u64)(s64)-EINTR;
            restart = 0;
        }
        u64 oldmask = t->sigblocked;
        if (setup_frame(er, sig, &act) < 0) kill_self_by_signal(SIGSEGV);
        t->sigblocked = oldmask | act.mask | ((act.flags & SA_NODEFER) ? 0 : SBIT(sig));
        t->sigblocked &= ~UNBLOCKABLE;
        if (act.flags & SA_RESETHAND) { a->handler = SIG_DFL; a->flags &= ~SA_SIGINFO; }
        return 1;
    }
    if (restart) { /* interrupted but nothing to run: transparently restart the system call */
        er->rax = (u64)t->sys_nr;
        er->rip -= 2;
    }
    return 0;
}

s64 sys_rt_sigreturn(struct regs *r) {
    struct task *t = current;
    struct rtframe f;
    u64 fr = r->rsp - 8;
    if (copy_from_user(&f, fr, sizeof f)) kill_self_by_signal(SIGSEGV);
    u64 *g = f.uc.gregs;
    struct exc_regs er;
    memset(&er, 0, sizeof er);
    er.r8 = g[G_R8]; er.r9 = g[G_R9]; er.r10 = g[G_R10]; er.r11 = g[G_R11];
    er.r12 = g[G_R12]; er.r13 = g[G_R13]; er.r14 = g[G_R14]; er.r15 = g[G_R15];
    er.rdi = g[G_RDI]; er.rsi = g[G_RSI]; er.rbp = g[G_RBP]; er.rbx = g[G_RBX];
    er.rdx = g[G_RDX]; er.rax = g[G_RAX]; er.rcx = g[G_RCX];
    er.rip = g[G_RIP]; er.rsp = g[G_RSP];
    if (er.rip >= 0x0000800000000000ULL || er.rsp >= 0x0000800000000000ULL) kill_self_by_signal(SIGSEGV);
    er.rflags = (g[G_EFL] & 0x8D5) | 0x202; /* CF PF AF ZF SF DF OF only; IF forced on */
    er.cs = 0x2b;
    er.ss = 0x23;
    t->sigblocked = f.uc.uc_sigmask & ~UNBLOCKABLE;
    if (f.uc.fpstate) {
        u8 fx[512] __attribute__((aligned(16)));
        if (!copy_from_user(fx, f.uc.fpstate, 512)) fxs_restore(fx);
    }
    tk_iret_user(&er);
    __builtin_unreachable();
}

/* called on every return to user mode from the syscall path */
static int t_flags_sigsusp(void) { return (current->flags & TF_SIGSUSP) != 0; }
static void syscall_exit_signals(struct regs *r) {
    struct exc_regs er;
    memset(&er, 0, sizeof er);
    er.r15 = r->r15; er.r14 = r->r14; er.r13 = r->r13; er.r12 = r->r12; er.r11 = r->r11; er.r10 = r->r10;
    er.r9 = r->r9; er.r8 = r->r8; er.rdi = r->rdi; er.rsi = r->rsi; er.rbp = r->rbp; er.rbx = r->rbx;
    er.rdx = r->rdx; er.rcx = r->rcx; er.rax = r->rax;
    er.rip = r->rcx; er.rflags = r->r11; er.rsp = r->rsp; er.cs = 0x2b; er.ss = 0x23;
    if (deliver_signals(&er, 1)) {
        er.rflags = (er.rflags & ~0x400ULL) | 0x202;
        tk_iret_user(&er);
    }
    if (t_flags_sigsusp()) { current->sigblocked = current->sigsaved; current->flags &= ~TF_SIGSUSP; }
    r->rax = er.rax;
    r->rcx = er.rip;
}

void sig_from_exc(struct exc_regs *r, int sig) {
    struct task *t = current;
    if (sig != SIGKILL) {
        struct ksigaction *a = &t->sh->act[sig];
        if ((t->sigblocked & SBIT(sig)) || a->handler == SIG_IGN) { /* cannot be handled: force default */
            a->handler = SIG_DFL;
            t->sigblocked &= ~SBIT(sig);
        }
    }
    t->sigpending |= SBIT(sig);
    deliver_signals(r, 0);
}

void tk_syscall_c(struct regs *r) {
    struct task *t = current;
    t->sys_nr = (int)r->rax;
    tk_in_syscall = 1;
    extern s64 tk_syscall_dispatch(struct regs *);
    if (t->abi) {
        extern s64 abi_syscall(struct regs *);
        r->rax = (u64)abi_syscall(r); /* foreign ABI: FreeBSD/OpenBSD/NetBSD/Darwin/Windows/Zircon (src/core/abi.c) */
    } else if (r->rax == 15) {
        sys_rt_sigreturn(r);
    } else {
        if (g_strace) kprintf("[%d] sys %llu(%llx, %llx, %llx, %llx)", t->tid, r->rax, r->rdi, r->rsi, r->rdx, r->r10);
        r->rax = (u64)tk_syscall_dispatch(r);
        if (g_strace) kprintf(" = %lld\n", (long long)r->rax);
    }
    tk_in_syscall = 0;
    if (signal_pending(t) || (s64)r->rax == -ERESTARTSYS) syscall_exit_signals(r);
}

/* ---------------- sleeping ---------------- */
void wake_chan(void *chan) {
    for (int i = 1; i < NTASK; i++)
        if (tasks[i].state == TS_SLEEP && tasks[i].chan == chan) wake_task(&tasks[i]);
}
void sleep_on(void *chan) {
    current->chan = chan;
    current->state = TS_SLEEP;
    schedule();
    current->chan = NULL;
}
int sleep_timeout(void *chan, u64 ms) {
    current->wake_at = uptime_ms() + (ms ? ms : 1);
    current->woke_by_timeout = 0;
    sleep_on(chan);
    int to = current->woke_by_timeout;
    current->wake_at = 0;
    current->woke_by_timeout = 0;
    return to;
}

/* ---------------- scheduler ---------------- */
static void free_task_slot(struct task *t) {
    sh_put(t->sh);
    t->sh = NULL;
    kfree(t->kstack);
    t->kstack = NULL;
    t->state = TS_FREE;
}

void reap_task(struct task *t) { free_task_slot(t); }

static int group_alive(int tgid, struct task *except) {
    for (int i = 1; i < NTASK; i++) {
        struct task *t = &tasks[i];
        if (t != except && t->state != TS_FREE && t->state != TS_ZOMBIE && t->tgid == tgid) return 1;
    }
    return 0;
}

static struct task *pick(void) {
    u64 now = uptime_ms();
    for (int i = 1; i < NTASK; i++) {
        struct task *t = &tasks[i];
        if (t->state == TS_FREE) continue;
        if (t->state == TS_SLEEP && t->wake_at && now >= t->wake_at) {
            t->wake_at = 0;
            t->woke_by_timeout = 1;
            wake_task(t);
        }
        if (t->alarm_at && now >= t->alarm_at) {
            t->alarm_at = t->itimer_interval ? now + t->itimer_interval : 0;
            send_signal(t, SIGALRM);
        }
        if (t->state == TS_ZOMBIE && (t->flags & TF_AUTOREAP) && t != current) free_task_slot(t);
    }
    int start = (int)(current - tasks);
    for (int k = 1; k <= NTASK; k++) {
        int idx = (start + k) % NTASK;
        if (idx == 0) continue;
        if (tasks[idx].state == TS_RUN) return &tasks[idx];
    }
    return &tasks[0];
}

static void switch_to(struct task *next) {
    struct task *prev = current;
    if (next == prev) return;
    if (prev->tid) {
        fx_save(prev->fx);
        prev->fsbase = rdmsr(0xC0000100);
    }
    current = next;
    tk_kstack_top = (u64)next->kstack + KSTACK;
    if (next->tid == 0) tk_kstack_top = (u64)tasks[0].kstack;
    tss_set_rsp0(tk_kstack_top);
    mm_activate(next->mm);
    if (next->tid) {
        fx_restore(next->fx);
        wrmsr(0xC0000100, next->fsbase);
    }
    tk_ctx_switch(&prev->ksp, next->ksp);
}

void schedule(void) {
    switch_to(pick());
}

void sched_init(void) {
    extern u8 *tk_boot_kstack;
    struct task *t = &tasks[0];
    memset(t, 0, sizeof *t);
    t->tid = t->tgid = 0;
    t->state = TS_RUN;
    strcpy(t->comm, "idle");
    t->kstack = (u8 *)tk_kstack_top; /* boot stack top; tasks[0].kstack is used as the *top* for idle */
    fx_init(t->fx);
    current = t;
    (void)tk_boot_kstack;
}

void sched_tick(struct exc_regs *r) {
    poll_devices();
    if ((r->cs & 3) != 3) return; /* interrupted the kernel (idle): nothing to preempt */
    current->utime++;
    schedule();
    if (signal_pending(current)) deliver_signals(r, 0);
}

/* ---------------- files / fs contexts ---------------- */
static struct files *files_dup(struct files *o) {
    struct files *n = kzalloc(sizeof *n);
    if (!n) return NULL;
    n->refs = 1;
    for (int i = 0; i < NFD; i++) {
        if (o->fd[i]) n->fd[i] = file_get(o->fd[i]);
        n->cloexec[i] = o->cloexec[i];
    }
    return n;
}
void files_put(struct files *f) {
    if (!f || --f->refs > 0) return;
    for (int i = 0; i < NFD; i++)
        if (f->fd[i]) file_put(f->fd[i]);
    kfree(f);
}
static struct fsctx *fs_dup(struct fsctx *o) {
    struct fsctx *n = kzalloc(sizeof *n);
    if (!n) return NULL;
    n->refs = 1;
    n->cwd = iget(o->cwd);
    n->umask = o->umask;
    return n;
}
static struct sighand *sh_dup(struct sighand *o) {
    struct sighand *n = kzalloc(sizeof *n);
    if (!n) return NULL;
    memcpy(n, o, sizeof *n);
    n->refs = 1;
    return n;
}

/* ---------------- fork / clone ---------------- */
#define CLONE_VM 0x100
#define CLONE_FS 0x200
#define CLONE_FILES 0x400
#define CLONE_SIGHAND 0x800
#define CLONE_PARENT 0x8000
#define CLONE_THREAD 0x10000
#define CLONE_SETTLS 0x80000
#define CLONE_PARENT_SETTID 0x100000
#define CLONE_CHILD_CLEARTID 0x200000
#define CLONE_VFORK 0x4000
#define CLONE_CHILD_SETTID 0x1000000

static struct task *task_alloc(void) {
    for (int i = 1; i < NTASK; i++) {
        if (tasks[i].state != TS_FREE) continue;
        struct task *t = &tasks[i];
        memset(t, 0, sizeof *t);
        t->tid = next_tid++;
        if (next_tid > 4000000) next_tid = 300;
        return t;
    }
    return NULL;
}

static void task_prime(struct task *c, const struct regs *r, u64 usp) {
    c->kstack = kmalloc(KSTACK);
    u8 *top = c->kstack + KSTACK;
    struct regs *cr = (struct regs *)(top - sizeof(struct regs));
    memcpy(cr, r, sizeof *cr);
    cr->rax = 0;
    if (usp) cr->rsp = usp;
    u64 *sp = (u64 *)cr;
    *--sp = (u64)tk_ret_user_entry;
    for (int i = 0; i < 8; i++) *--sp = 0;
    c->ksp = (u64)sp;
}

s64 do_clone(u64 flags, u64 stack, u64 ptid, u64 ctid, u64 tls, struct regs *r) {
    struct task *p = current;
    struct task *c = task_alloc();
    if (!c) return -EAGAIN;
    int slot_ok = 1;
    c->state = TS_FREE; /* stays unschedulable until fully built */
    c->mm = (flags & CLONE_VM) ? mm_get(p->mm) : mm_fork(p->mm);
    if (!c->mm) slot_ok = 0;
    c->files = (flags & CLONE_FILES) ? (p->files->refs++, p->files) : files_dup(p->files);
    c->fs = (flags & CLONE_FS) ? (p->fs->refs++, p->fs) : fs_dup(p->fs);
    c->sh = (flags & CLONE_SIGHAND) ? (p->sh->refs++, p->sh) : sh_dup(p->sh);
    if (!c->files || !c->fs || !c->sh) slot_ok = 0;
    if (slot_ok) {
        task_prime(c, r, stack);
        if (!c->kstack) slot_ok = 0;
    }
    if (!slot_ok) {
        if (c->mm) mm_put(c->mm);
        if (c->files) files_put(c->files);
        if (c->fs) fs_put(c->fs);
        if (c->sh) sh_put(c->sh);
        kfree(c->kstack);
        c->state = TS_FREE;
        return -ENOMEM;
    }
    c->tgid = (flags & CLONE_THREAD) ? p->tgid : c->tid;
    c->ppid = (flags & (CLONE_PARENT | CLONE_THREAD)) ? p->ppid : p->tgid;
    c->pgid = p->pgid;
    c->sid = p->sid;
    c->exit_signal = (flags & CLONE_THREAD) ? 0 : (int)(flags & 0xff);
    c->sigblocked = p->sigblocked;
    c->uid = p->uid; c->gid = p->gid; c->euid = p->euid; c->egid = p->egid; c->suid = p->suid; c->sgid = p->sgid;
    c->nice = p->nice;
    c->rlim_nofile = p->rlim_nofile;
    c->abi = p->abi;
    memcpy(c->abi_a, p->abi_a, sizeof c->abi_a);
    c->start_ms = uptime_ms();
    memcpy(c->comm, p->comm, sizeof c->comm);
    memcpy(c->exe, p->exe, sizeof c->exe);
    memcpy(c->cmdline, p->cmdline, sizeof c->cmdline);
    c->cmdlen = p->cmdlen;
    fx_save(c->fx);
    c->fsbase = (flags & CLONE_SETTLS) ? tls : rdmsr(0xC0000100);
    if (flags & CLONE_THREAD) c->flags |= TF_AUTOREAP;
    if (flags & CLONE_CHILD_CLEARTID) c->clear_tid = ctid;
    int tid = c->tid;
    if (flags & CLONE_PARENT_SETTID) put_user_u32(ptid, (u32)tid);
    if (flags & CLONE_CHILD_SETTID) {
        u32 *k = mm_kptr(c->mm, ctid, 1);
        if (k) *k = (u32)tid;
    }
    if (flags & CLONE_VFORK) {
        c->vfork_parent = p;
        p->vfork_wait = 1;
    }
    c->state = TS_RUN;
    if (flags & CLONE_VFORK) {
        while (p->vfork_wait && !(p->sigpending & SBIT(SIGKILL))) sleep_on(&p->vfork_wait);
        p->vfork_wait = 0;
    }
    return tid;
}

static void vfork_release(struct task *t) {
    if (t->vfork_parent) {
        t->vfork_parent->vfork_wait = 0;
        wake_chan(&t->vfork_parent->vfork_wait);
        t->vfork_parent = NULL;
    }
}

/* ---------------- exit / wait ---------------- */
extern void futex_wake_addr(struct mm *mm, u64 addr, int n);

__attribute__((noreturn)) void do_exit(int status) {
    struct task *t = current;
    t->flags |= TF_EXITING;
    if (t->clear_tid && t->mm) {
        u32 z = 0;
        if (mm_range_ok(t->mm, t->clear_tid, 4, 1)) {
            copy_to_user(t->clear_tid, &z, 4);
            futex_wake_addr(t->mm, t->clear_tid, 1);
        }
        t->clear_tid = 0;
    }
    vfork_release(t);
    int leader = t->tid == t->tgid;
    if (leader) gui_win_cleanup(t->tgid); /* windows of an exiting program close with it */
    files_put(t->files); t->files = NULL;
    fs_put(t->fs); t->fs = NULL;
    {
        struct mm *m = t->mm;
        t->mm = NULL;
        mm_activate(NULL);
        if (m) mm_put(m);
    }
    if (leader) {
        for (int i = 1; i < NTASK; i++) { /* reparent children to init */
            struct task *c = &tasks[i];
            if (c->state != TS_FREE && c->ppid == t->tgid && c != t) {
                c->ppid = 1;
                if (c->state == TS_ZOMBIE) send_signal(task_by_tid(1), SIGCHLD);
            }
        }
    }
    t->exit_status = status;
    struct task *par = task_by_tid(t->ppid);
    if (leader) {
        if (par && (par->sh->act[SIGCHLD].handler == SIG_IGN || (par->sh->act[SIGCHLD].flags & SA_NOCLDWAIT)))
            t->flags |= TF_AUTOREAP;
        if (!par) t->flags |= TF_AUTOREAP;
    }
    if (t->tid == 1 && leader) g_respawn_init = 1;
    t->state = TS_ZOMBIE; /* t->sh stays valid until the slot is reaped */
    if (leader && par && t->exit_signal) send_signal(par, t->exit_signal);
    wake_chan(&child_event);
    wake_chan(&io_event);
    schedule();
    for (;;) tk_halt();
}
__attribute__((noreturn)) void do_exit_group(int status) {
    struct task *t = current;
    for (int i = 1; i < NTASK; i++) {
        struct task *o = &tasks[i];
        if (o != t && o->state != TS_FREE && o->state != TS_ZOMBIE && o->tgid == t->tgid) {
            o->sigpending |= SBIT(SIGKILL);
            if (o->state == TS_SLEEP || o->state == TS_STOP) { o->state = TS_RUN; o->chan = NULL; }
        }
    }
    do_exit(status);
}

#define WNOHANG 1
#define WUNTRACED 2
#define WCONTINUED 8

s64 do_wait_core(int pid, int *status, int options, int *outpid) {
    struct task *me = current;
    for (;;) {
        int found = 0;
        for (int i = 1; i < NTASK; i++) {
            struct task *t = &tasks[i];
            if (t->state == TS_FREE || t->tid != t->tgid || t->ppid != me->tgid || t == me) continue;
            if (pid > 0 && t->tgid != pid) continue;
            if (pid == 0 && t->pgid != me->pgid) continue;
            if (pid < -1 && t->pgid != -pid) continue;
            found = 1;
            if (t->state == TS_ZOMBIE && !group_alive(t->tgid, t)) {
                int tid = t->tid;
                *status = t->exit_status;
                *outpid = tid;
                if (!(options & 0x01000000)) { /* WNOWAIT leaves the zombie in place */
                    for (int k = 1; k < NTASK; k++) /* reap remaining zombie threads of the group */
                        if (tasks[k].state == TS_ZOMBIE && tasks[k].tgid == tid && &tasks[k] != t) free_task_slot(&tasks[k]);
                    free_task_slot(t);
                }
                return tid;
            }
            if (t->state == TS_STOP && (options & WUNTRACED) && !t->stop_reported) {
                t->stop_reported = 1;
                *status = (t->stop_sig << 8) | 0x7f;
                *outpid = t->tid;
                return t->tid;
            }
            if (t->state != TS_STOP && t->state != TS_ZOMBIE && (options & WCONTINUED) && !t->cont_reported &&
                t->stop_sig == 0 && t->stop_reported) {
                t->cont_reported = 1;
                *status = 0xffff;
                *outpid = t->tid;
                return t->tid;
            }
        }
        if (!found) return -ECHILD;
        if (options & WNOHANG) { *outpid = 0; return 0; }
        if (signal_pending(me)) return -ERESTARTSYS;
        sleep_on(&child_event);
        if (signal_pending(me)) return -ERESTARTSYS;
    }
}

s64 do_wait4(int pid, u64 status, int options, u64 rusage) {
    int st = 0, op = 0;
    s64 r = do_wait_core(pid, &st, options, &op);
    if (r > 0) {
        if (status) put_user_u32(status, (u32)st);
        if (rusage) {
            u8 z[144];
            memset(z, 0, sizeof z);
            copy_to_user(rusage, z, sizeof z);
        }
    }
    return r;
}

/* ---------------- execve ---------------- */
int do_execve(const char *path, int argc, char **argv, int envc, char **envp, struct regs *r) {
    struct task *t = current;
    struct exec_info ei;
    int rc = elf_load(path, argc, argv, envc, envp, &ei, 0);
    if (rc) return rc;
    /* point of no return */
    for (int i = 0; i < NFD; i++)
        if (t->files->cloexec[i] && t->files->fd[i]) {
            file_put(t->files->fd[i]);
            t->files->fd[i] = NULL;
            t->files->cloexec[i] = 0;
        }
    if (t->sh->refs > 1) {
        struct sighand *n = sh_dup(t->sh);
        if (n) { sh_put(t->sh); t->sh = n; }
    }
    for (int s = 1; s <= NSIG; s++)
        if (t->sh->act[s].handler > SIG_IGN) memset(&t->sh->act[s], 0, sizeof t->sh->act[s]);
    for (int i = 1; i < NTASK; i++) { /* other threads die with the old image */
        struct task *o = &tasks[i];
        if (o != t && o->state != TS_FREE && o->state != TS_ZOMBIE && o->tgid == t->tgid) {
            o->sigpending |= SBIT(SIGKILL);
            if (o->state == TS_SLEEP || o->state == TS_STOP) { o->state = TS_RUN; o->chan = NULL; }
        }
    }
    struct mm *old = t->mm;
    t->mm = ei.mm;
    mm_activate(t->mm);
    if (old) mm_put(old);
    t->altstack_sp = t->altstack_size = 0;
    t->altstack_flags = 2;
    t->clear_tid = 0;
    task_set_name(t, ei.exe[0] ? ei.exe : path);
    int n = 0;
    for (int i = 0; i < argc && n < (int)sizeof t->cmdline - 1; i++) {
        int l = (int)strlen(argv[i]) + 1;
        if (n + l > (int)sizeof t->cmdline) l = (int)sizeof t->cmdline - n;
        memcpy(t->cmdline + n, argv[i], l);
        n += l;
    }
    t->cmdlen = n;
    t->fsbase = 0;
    wrmsr(0xC0000100, 0);
    fx_init(t->fx);
    fx_restore(t->fx);
    vfork_release(t);
    t->abi = (u8)ei.abi;
    t->abi_hint = 0;
    memcpy(t->abi_a, ei.abi_a, sizeof t->abi_a);
    memset(r, 0, sizeof *r);
    r->rcx = ei.entry;
    r->rsp = ei.sp;
    r->rdi = ei.rdi;
    r->rsi = ei.rsi;
    r->r11 = 0x202;
    return 0;
}

/* ---------------- boot of PID 1 ---------------- */
void spawn_init(const char *path) {
    struct task *t = task_alloc();
    if (!t) panic("no task slot for init");
    t->tid = 1;
    next_tid = 2;
    t->tgid = 1;
    t->ppid = 0;
    t->pgid = t->sid = 1;
    t->exit_signal = SIGCHLD;
    t->files = kzalloc(sizeof *t->files);
    t->files->refs = 1;
    for (int i = 0; i < 3; i++) t->files->fd[i] = file_new(FT_TTY, O_RDWR);
    t->fs = kzalloc(sizeof *t->fs);
    t->fs->refs = 1;
    t->fs->cwd = iget(vfs_root());
    t->fs->umask = 022;
    t->sh = kzalloc(sizeof *t->sh);
    t->sh->refs = 1;
    t->rlim_nofile = 1024;
    t->start_ms = uptime_ms();
    t->altstack_flags = 2;
    fx_init(t->fx);
    char *av[2] = {(char *)path, NULL};
    struct exec_info ei;
    int rc = elf_load(path, 1, av, 0, NULL, &ei, 0);
    if (rc) panic("cannot start init");
    t->mm = ei.mm;
    task_set_name(t, ei.exe[0] ? ei.exe : path);
    strcpy(t->cmdline, path);
    t->cmdlen = (int)strlen(path) + 1;
    struct regs r;
    memset(&r, 0, sizeof r);
    r.rcx = ei.entry;
    r.rsp = ei.sp;
    r.r11 = 0x202;
    task_prime(t, &r, 0);
    tty_set_sid(1);
    tty_set_fg(1);
    t->state = TS_RUN;
}

struct bootinfo *g_bi;
void sys_init(struct bootinfo *bi) { g_bi = bi; }
