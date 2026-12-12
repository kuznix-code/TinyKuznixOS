/* TinyKuznixOS - /proc (generated on open; inodes are transient) */
#include "../tk.h"

enum { PK_PIDDIR = 1, PK_CMDLINE, PK_COMM, PK_STAT, PK_STATUS, PK_EXE, PK_CWD, PK_MAPS, PK_ENVIRON, PK_SELF,
       PK_MEMINFO = 20, PK_UPTIME, PK_VERSION, PK_CPUINFO, PK_TSTAT, PK_LOADAVG, PK_MOUNTS, PK_FILESYSTEMS, PK_TCMDLINE,
       PK_DEVICES, PK_TSELF_STAT, PK_PARTITIONS };

static const struct { const char *name; int pk; } top_names[] = {
    {"self", PK_SELF}, {"meminfo", PK_MEMINFO}, {"uptime", PK_UPTIME}, {"version", PK_VERSION},
    {"cpuinfo", PK_CPUINFO}, {"stat", PK_TSTAT}, {"loadavg", PK_LOADAVG}, {"mounts", PK_MOUNTS},
    {"filesystems", PK_FILESYSTEMS}, {"cmdline", PK_TCMDLINE}, {"devices", PK_DEVICES}, {"partitions", PK_PARTITIONS}, {NULL, 0}};
static const struct { const char *name; int pk; } pid_names[] = {
    {"cmdline", PK_CMDLINE}, {"comm", PK_COMM}, {"stat", PK_STAT}, {"status", PK_STATUS}, {"exe", PK_EXE},
    {"cwd", PK_CWD}, {"maps", PK_MAPS}, {"environ", PK_ENVIRON}, {NULL, 0}};

static struct inode *mk(struct inode *dir, int pk, int pid, u32 mode) {
    struct inode *i = vfs_new_inode(mode);
    if (!i) return NULL;
    i->kind = (mode & S_IFMT) == S_IFDIR ? IK_PROCDIR : IK_PROC;
    i->pk = pk;
    i->pid = pid;
    i->parent = dir;
    i->nlink = 1;
    if ((mode & S_IFMT) == S_IFLNK) {
        char b[200];
        if (pk == PK_SELF) ksnprintf(b, sizeof b, "%d", current->tgid);
        else {
            struct task *t = task_by_tid(pid);
            if (pk == PK_EXE) strncpy0(b, t && t->exe[0] ? t->exe : "", sizeof b);
            else if (t && t->fs && t->fs->cwd) vfs_path_of(t->fs->cwd, b, sizeof b);
            else b[0] = 0;
        }
        i->link = kstrdup(b);
        i->size = strlen(b);
    }
    return i;
}

int procfs_lookup(struct inode *dir, const char *name, struct inode **out) {
    if (dir->pk == 0) { /* /proc itself (or its real inode) */
        for (int k = 0; top_names[k].name; k++)
            if (!strcmp(name, top_names[k].name)) {
                u32 m = top_names[k].pk == PK_SELF ? S_IFLNK | 0777 : S_IFREG | 0444;
                *out = mk(dir, top_names[k].pk, 0, m);
                return *out ? 0 : -ENOMEM;
            }
        int pid = 0, ok = name[0] != 0;
        for (const char *c = name; *c; c++) {
            if (*c < '0' || *c > '9') { ok = 0; break; }
            pid = pid * 10 + (*c - '0');
        }
        if (ok) {
            struct task *t = task_by_tid(pid);
            if (!t || t->tid != t->tgid) return -ENOENT;
            *out = mk(dir, PK_PIDDIR, pid, S_IFDIR | 0555);
            return *out ? 0 : -ENOMEM;
        }
        return -ENOENT;
    }
    if (dir->pk == PK_PIDDIR) {
        if (!task_by_tid(dir->pid)) return -ENOENT;
        for (int k = 0; pid_names[k].name; k++)
            if (!strcmp(name, pid_names[k].name)) {
                int pk = pid_names[k].pk;
                u32 m = (pk == PK_EXE || pk == PK_CWD) ? S_IFLNK | 0777 : S_IFREG | 0444;
                *out = mk(dir, pk, dir->pid, m);
                return *out ? 0 : -ENOMEM;
            }
    }
    return -ENOENT;
}

int procfs_readdir(struct inode *dir, u64 idx, char *name, u64 *ino, int *type) {
    if (idx == 0) { strcpy(name, "."); *ino = dir->ino; *type = 4; return 0; }
    if (idx == 1) { strcpy(name, ".."); *ino = 1; *type = 4; return 0; }
    u64 k = idx - 2;
    if (dir->pk == PK_PIDDIR) {
        for (int j = 0; pid_names[j].name; j++)
            if (k-- == 0) {
                strcpy(name, pid_names[j].name);
                *ino = 1000 + (u64)j;
                *type = (pid_names[j].pk == PK_EXE || pid_names[j].pk == PK_CWD) ? 10 : 8;
                return 0;
            }
        return -1;
    }
    for (int j = 0; top_names[j].name; j++)
        if (k-- == 0) {
            strcpy(name, top_names[j].name);
            *ino = 2000 + (u64)j;
            *type = top_names[j].pk == PK_SELF ? 10 : 8;
            return 0;
        }
    for (int i = 1; i < NTASK; i++) {
        struct task *t = &tasks[i];
        if (t->state == TS_FREE || t->tid != t->tgid) continue;
        if (k-- == 0) {
            ksnprintf(name, 32, "%d", t->tid);
            *ino = 100000 + (u64)t->tid;
            *type = 4;
            return 0;
        }
    }
    return -1;
}

/* tiny printf-into-growing-buffer helper built on ksnprintf (varargs forwarded through a fixed argument window) */
static void app(char **buf, u64 *len, u64 *cap, const char *s) {
    u64 n = strlen(s);
    if (*len + n + 1 > *cap) {
        u64 nc = (*cap ? *cap * 2 : 1024);
        while (nc < *len + n + 1) nc *= 2;
        char *nb = krealloc(*buf, nc);
        if (!nb) return;
        *buf = nb;
        *cap = nc;
    }
    memcpy(*buf + *len, s, n + 1);
    *len += n;
}
#define P(...) do { char _t[512]; ksnprintf(_t, sizeof _t, __VA_ARGS__); app(&b, &len, &cap, _t); } while (0)

static u64 mem_kb(u64 pages) { return pages * 4; }

int procfs_gen(struct inode *i, char **out, u64 *outlen) {
    char *b = NULL;
    u64 len = 0, cap = 0;
    struct task *t = i->pid ? task_by_tid(i->pid) : NULL;
    u64 up = uptime_ms();
    switch (i->pk) {
    case PK_MEMINFO: {
        /* MemTotal = all RAM the machine reports as usable, MemFree = what the kernel can still hand out, so
         * "used" (total - free) is everything in use, kernel included. */
        u64 tot = mem_total_bytes() / 1024, fr = mem_free_bytes() / 1024;
        u64 rtot, ravail, rused;
        ramdisk_stat(&rtot, &ravail, &rused);
        P("MemTotal:       %llu kB\nMemFree:        %llu kB\nMemAvailable:   %llu kB\nBuffers:               0 kB\n", tot, fr, fr);
        P("Cached:                0 kB\nSwapTotal:             0 kB\nSwapFree:              0 kB\n");
        P("Shmem:        %9llu kB\nSlab:           %llu kB\n", mem_kb(rused), (kheap_total() - kheap_free()) / 1024);
        break;
    }
    case PK_UPTIME: P("%llu.%02llu %llu.%02llu\n", up / 1000, up % 1000 / 10, up / 1000, up % 1000 / 10); break;
    case PK_VERSION: P(TK_NAME " version " TK_VERSION " (clang) #1\n"); break;
    case PK_CPUINFO: {
        u32 a, bb, c, d;
        char vendor[13], brand[49];
        __asm__ volatile("cpuid" : "=a"(a), "=b"(bb), "=c"(c), "=d"(d) : "a"(0), "c"(0));
        memcpy(vendor, &bb, 4); memcpy(vendor + 4, &d, 4); memcpy(vendor + 8, &c, 4); vendor[12] = 0;
        __asm__ volatile("cpuid" : "=a"(a) : "a"(0x80000000u) : "ebx", "ecx", "edx");
        brand[0] = 0;
        if (a >= 0x80000004u) {
            for (u32 k = 0; k < 3; k++) {
                __asm__ volatile("cpuid" : "=a"(a), "=b"(bb), "=c"(c), "=d"(d) : "a"(0x80000002u + k), "c"(0));
                memcpy(brand + k * 16, &a, 4); memcpy(brand + k * 16 + 4, &bb, 4);
                memcpy(brand + k * 16 + 8, &c, 4); memcpy(brand + k * 16 + 12, &d, 4);
            }
            brand[48] = 0;
        }
        const char *bp = brand;
        while (*bp == ' ') bp++;
        P("processor\t: 0\nvendor_id\t: %s\nmodel name\t: %s\ncpu MHz\t\t: %llu.000\ncache size\t: 0 KB\n", vendor,
          *bp ? bp : "x86-64 CPU", g_bi->tsc_per_ms / 1000);
        P("cpu cores\t: 1\nflags\t\t: fpu sse sse2 lm\nbogomips\t: %llu.00\n\n", g_bi->tsc_per_ms * 2 / 1000);
        break;
    }
    case PK_TSTAT: {
        P("cpu  %llu 0 %llu %llu 0 0 0 0 0 0\ncpu0 %llu 0 %llu %llu 0 0 0 0 0 0\n", tk_ticks, 0ULL, up / 4, tk_ticks, 0ULL, up / 4);
        P("ctxt 0\nbtime %llu\nprocesses %d\nprocs_running 1\nprocs_blocked 0\n", realtime_sec() - up / 1000, task_count());
        break;
    }
    case PK_LOADAVG: P("0.00 0.00 0.00 1/%d %d\n", task_count(), current->tgid); break;
    case PK_MOUNTS: P("rootfs / rootfs rw 0 0\nproc /proc proc rw 0 0\ndevtmpfs /dev devtmpfs rw 0 0\n"); break;
    case PK_FILESYSTEMS: P("nodev\trootfs\nnodev\tproc\nnodev\tdevtmpfs\n"); break;
    case PK_TCMDLINE: P("BOOT_IMAGE=/EFI/BOOT/BOOTX64.EFI " TK_NAME "\n"); break;
    case PK_PARTITIONS: {
        P("major minor  #blocks  name\n\n");
        for (int k = 0; k < blk_count(); k++) {
            char nm[16]; u64 bytes; u32 ssz; int ro;
            if (blk_info(k, nm, &bytes, &ssz, &ro)) continue;
            P("%4d %5d %9llu %s\n", 8, k, bytes / 1024, nm);
        }
        break;
    }
    case PK_DEVICES: P("Character devices:\n  1 mem\n  4 tty\n  5 /dev/tty\n"); break;
    case PK_CMDLINE:
        if (t && t->cmdlen) {
            b = kmalloc((u64)t->cmdlen + 1);
            if (b) { memcpy(b, t->cmdline, (u64)t->cmdlen); b[t->cmdlen] = 0; len = (u64)t->cmdlen; }
        }
        break;
    case PK_COMM: if (t) P("%s\n", t->comm); break;
    case PK_ENVIRON: break;
    case PK_STAT: {
        if (!t) break;
        u64 vsz = t->mm ? t->mm->rss * 4096 : 0;
        P("%d (%s) %c %d %d %d 0 %d 0 0 0 0 0 %llu %llu 0 0 20 %d 1 0 %llu %llu %llu 18446744073709551615 0 0 0 0 0 0 0 0 0 0 0 0 17 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n",
          t->tid, t->comm, stat_task_state(t), t->ppid, t->pgid, t->sid, tty_fg(), t->utime, t->stime, t->nice,
          t->start_ms / 10, vsz, t->mm ? t->mm->rss : 0ULL);
        break;
    }
    case PK_STATUS: {
        if (!t) break;
        int st = stat_task_state(t);
        const char *sn = st == 'R' ? "R (running)" : st == 'S' ? "S (sleeping)" : st == 'T' ? "T (stopped)" : "Z (zombie)";
        int thr = 0;
        for (int k = 1; k < NTASK; k++) thr += tasks[k].state != TS_FREE && tasks[k].tgid == t->tgid;
        P("Name:\t%s\nState:\t%s\nTgid:\t%d\nPid:\t%d\nPPid:\t%d\nUid:\t%u\t%u\t%u\t%u\nGid:\t%u\t%u\t%u\t%u\n", t->comm, sn,
          t->tgid, t->tid, t->ppid, t->uid, t->euid, t->suid, t->uid, t->gid, t->egid, t->sgid, t->gid);
        P("VmRSS:\t%llu kB\nThreads:\t%d\nSigPnd:\t%016llx\nSigBlk:\t%016llx\n", mem_kb(t->mm ? t->mm->rss : 0), thr,
          t->sigpending, t->sigblocked);
        break;
    }
    case PK_MAPS: {
        if (!t || !t->mm) break;
        for (int k = 0; k < t->mm->nvma; k++) {
            struct vma *v = &t->mm->vmas[k];
            P("%08llx-%08llx %c%c%c%c %08llx 00:00 0 %s\n", v->start, v->end, (v->prot & 1) ? 'r' : '-',
              (v->prot & 2) ? 'w' : '-', (v->prot & 4) ? 'x' : '-', 'p', v->off,
              (v->flags & VM_STACK) ? "[stack]" : (v->flags & VM_BRK) ? "[heap]" : "");
        }
        break;
    }
    }
    if (!b) b = kzalloc(1);
    *out = b;
    *outlen = i->pk == PK_CMDLINE ? len : strlen(b);
    return 0;
}
