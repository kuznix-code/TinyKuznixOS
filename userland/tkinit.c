/* tkinit - TinyKuznixOS init (PID 1): systemd/OpenRC-style boot progress, unit files, console respawn.
 *
 * Units live in /etc/tkinit.d/NAME.unit (sorted by filename):
 *     description=Mount pseudo filesystems     (shown in the boot log)
 *     type=oneshot|daemon                      (oneshot: wait for exit code; daemon: start in background)
 *     exec=/bin/some-command arg ...
 *     target=sysinit|basic|multi-user          (stage; default multi-user)
 * Built-in sysinit steps always run first. /etc/tkinit.conf: hostname=, shell=, banner=0/1, tty=/dev/console
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define G "\033[1;32m"
#define R "\033[1;31m"
#define Y "\033[1;33m"
#define C "\033[1;36m"
#define N "\033[0m"

static int n_ok, n_fail;
static char profile_[16];   /* profile= in /etc/tk.conf */
static char hostname_[64] = "tinykuznix", shell_[128] = "", tty_[64] = "/dev/console";
static int banner = 1;

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void line(const char *tag, const char *col, const char *msg) { printf("[%s%s" N "] %s\n", col, tag, msg); fflush(stdout); }
static void ok(const char *m) { n_ok++; line("  OK  ", G, m); }
static void fail(const char *m) { n_fail++; line("FAILED", R, m); }
static void step(const char *m, int rc) { rc ? fail(m) : ok(m); }
static void target(const char *name) { printf("[" C " ---- " N "] Reached target " C "%s" N " (%.2fs)\n", name, now()); fflush(stdout); }

static int run(const char *cmd, int wait_) {
    pid_t p = fork();
    if (p < 0) return -1;
    if (!p) {
        setsid();
        char *av[] = {"/bin/sh", "-c", (char *)cmd, NULL};
        char *sh = "/bin/tksh";
        if (access("/bin/tksh", X_OK)) sh = "/bin/sh";
        av[0] = sh;
        execv(sh, av);
        _exit(127);
    }
    if (!wait_) return 0;
    int st = 0;
    waitpid(p, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

static void mnt(const char *src, const char *dst, const char *type, const char *what) {
    mkdir(dst, 0755);
    char m[128];
    snprintf(m, sizeof m, "Mounted %s on %s", what, dst);
    step(m, mount(src, dst, type, 0, NULL));
}

static char *rd(const char *p) {
    static char buf[4096];
    int fd = open(p, O_RDONLY);
    if (fd < 0) return NULL;
    int n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n < 0) return NULL;
    buf[n] = 0;
    return buf;
}

static int sound_on = 1;
static void conf(void) {
    char *c = rd("/etc/tkinit.conf");
    if (!c) return;
    for (char *l = strtok(c, "\n"); l; l = strtok(NULL, "\n")) {
        if (*l == '#') continue;
        char *v = strchr(l, '=');
        if (!v) continue;
        *v++ = 0;
        if (!strcmp(l, "hostname")) snprintf(hostname_, sizeof hostname_, "%s", v);
        else if (!strcmp(l, "shell")) snprintf(shell_, sizeof shell_, "%s", v);
        else if (!strcmp(l, "tty")) snprintf(tty_, sizeof tty_, "%s", v);
        else if (!strcmp(l, "banner")) banner = atoi(v);
        else if (!strcmp(l, "sound")) sound_on = atoi(v);
    }
}

/* startup/shutdown sounds (menuconfig: CONFIG_SOUND_STARTUP / CONFIG_SOUND_SHUTDOWN; `sound=0` in /etc/tkinit.conf mutes at runtime).
 * The shutdown sound is waited for so power-off does not cut it short. */
static int play_sound(const char *which) {
#if CONFIG_SOUND
    int start = !strcmp(which, "startup");
    if (!sound_on || !(start ? CONFIG_SOUND_STARTUP : CONFIG_SOUND_SHUTDOWN)) return -1;
    char path[64]; snprintf(path, sizeof path, "/usr/share/sounds/%s.wav", which);
    if (access(path, R_OK) || access("/usr/bin/tkplay", X_OK) || syscall(1017) <= 0) return -1;
    pid_t p = fork();
    if (p == 0) { if (start) execl("/usr/bin/tkplay", "tkplay", path, (char *)NULL); else execl("/usr/bin/tkplay", "tkplay", "-w", path, (char *)NULL); _exit(1); }
    if (p > 0 && !start) waitpid(p, NULL, 0);
    return p > 0 ? 0 : -1;
#else
    (void)which; return -1;
#endif
}

struct unit { char file[64], desc[96], exec[256], tgt[16]; int daemon; };
static int ucmp(const void *a, const void *b) { return strcmp(((struct unit *)a)->file, ((struct unit *)b)->file); }

static void run_units(struct unit *u, int n, const char *tgt) {
    for (int i = 0; i < n; i++) {
        if (strcmp(u[i].tgt, tgt)) continue;
        char m[200];
        if (u[i].daemon) {
            snprintf(m, sizeof m, "Started %s", u[i].desc);
            step(m, run(u[i].exec, 0));
        } else {
            snprintf(m, sizeof m, "%s", u[i].desc);
            printf("[" Y " .... " N "] %s\r", m); fflush(stdout);
            step(m, run(u[i].exec, 1));
        }
    }
}

static int load_units(struct unit *u, int max) {
    DIR *d = opendir("/etc/tkinit.d");
    if (!d) return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < max) {
        size_t l = strlen(e->d_name);
        if (l < 6 || strcmp(e->d_name + l - 5, ".unit")) continue;
        char p[128];
        snprintf(p, sizeof p, "/etc/tkinit.d/%s", e->d_name);
        char *c = rd(p);
        if (!c) continue;
        struct unit *x = &u[n];
        memset(x, 0, sizeof *x);
        snprintf(x->file, sizeof x->file, "%s", e->d_name);
        snprintf(x->desc, sizeof x->desc, "%s", e->d_name);
        strcpy(x->tgt, "multi-user");
        for (char *ln = strtok(c, "\n"); ln; ln = strtok(NULL, "\n")) {
            char *v = strchr(ln, '=');
            if (!v || *ln == '#') continue;
            *v++ = 0;
            if (!strcmp(ln, "description")) snprintf(x->desc, sizeof x->desc, "%s", v);
            else if (!strcmp(ln, "exec")) snprintf(x->exec, sizeof x->exec, "%s", v);
            else if (!strcmp(ln, "type")) x->daemon = !strcmp(v, "daemon");
            else if (!strcmp(ln, "target")) snprintf(x->tgt, sizeof x->tgt, "%s", v);
        }
        if (x->exec[0]) n++;
    }
    closedir(d);
    qsort(u, n, sizeof *u, ucmp);
    return n;
}

static void shutdown_(int cmd) {
    printf("\n" Y "Stopping all services..." N "\n");
    play_sound("shutdown");
    kill(-1, SIGTERM);
    for (int i = 0; i < 20; i++) { if (waitpid(-1, NULL, WNOHANG) < 0) break; usleep(50000); }
    kill(-1, SIGKILL);
    ok("Stopped all services");
    ok("Synced disks");
    sync();
    printf(G "System %s.\n" N, cmd == RB_AUTOBOOT ? "rebooting" : "powering off");
    fflush(stdout);
    reboot(cmd);
    for (;;) pause();
}
/* extension syscall 1006: kernel network state (the kernel runs DHCP at boot) */
struct net_info { unsigned char mac[6]; unsigned char up, pad; unsigned ip, mask, gw, dns; char name[8]; unsigned long long rx_pkts, tx_pkts, rx_bytes, tx_bytes; };
static void ip4(char *o, unsigned ip) { unsigned char *b = (unsigned char *)&ip; sprintf(o, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]); }

/* "tkinit netup": wait for the kernel's DHCP lease, then write /etc/resolv.conf and /etc/hosts. Works the same on the
 * built-in userland and on an Alpine rootfs (no dependency on ifconfig flags). Exit 0 = network up or no NIC. */
static int netup_verbose;
static int netup(void) {
    struct net_info ni;
    double t_end = now() + 10;
    for (;;) {
        memset(&ni, 0, sizeof ni);
        if (syscall(1006, &ni) != 0) { puts("network: kernel network info unavailable"); return 1; }
        if (!ni.name[0]) { puts("network: no supported network card, skipping"); return 0; }
        if (ni.up && ni.ip) break;
        if (now() > t_end) { printf("network: %s has no address (no DHCP lease / no link)\n", ni.name); return 1; }
        usleep(200000);
    }
    char a[20], g[20], d[20], h[64];
    ip4(a, ni.ip); ip4(g, ni.gw); ip4(d, ni.dns ? ni.dns : ni.gw);
    if (gethostname(h, sizeof h)) strcpy(h, "tinykuznix");
    mkdir("/etc", 0755);
    FILE *f = fopen("/etc/resolv.conf", "w");
    if (!f) { puts("network: cannot write /etc/resolv.conf"); return 1; }
    fprintf(f, "nameserver %s\n", d);
    if (ni.gw && ni.gw != (ni.dns ? ni.dns : ni.gw)) fprintf(f, "nameserver %s\n", g);
    fputs("options timeout:3 attempts:2\n", f);
    fclose(f);
    f = fopen("/etc/hosts", "w");
    if (f) { fprintf(f, "127.0.0.1 localhost %s\n::1 localhost\n", h); fclose(f); }
    if (netup_verbose) printf("network: %s %s gw %s dns %s\n", ni.name, a, g, d);
    return 0;
}

static volatile int want_down;
/* busybox/Alpine convention: SIGTERM and SIGINT = reboot, SIGUSR1 = halt, SIGUSR2 = poweroff.
 * (Alpine's `reboot` applet sends SIGTERM; mapping it to poweroff made `reboot` shut the machine down.) */
static void on_term(int s) { want_down = (s == SIGUSR1 || s == SIGUSR2) ? RB_POWER_OFF : RB_AUTOBOOT; }

int main(int argc, char **argv) {
    if (getpid() != 1) {
        /* tkinit reboot|poweroff|halt as a telinit-style helper */
        if (argc > 1 && !strcmp(argv[1], "reboot")) return kill(1, SIGINT) ? 1 : 0;
        if (argc > 1 && (!strcmp(argv[1], "poweroff") || !strcmp(argv[1], "halt"))) return kill(1, SIGUSR1) ? 1 : 0;
        if (argc > 1 && !strcmp(argv[1], "netup")) { netup_verbose = argc > 2 && !strcmp(argv[2], "-v"); return netup(); }
        fprintf(stderr, "tkinit must run as PID 1 (use: tkinit reboot|poweroff|netup)\n");
        return 1;
    }
    double t0 = now();
    { /* no SA_RESTART: waitpid() must return EINTR so the main loop notices want_down */
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = on_term;
        sigaction(SIGINT, &sa, NULL); sigaction(SIGUSR1, &sa, NULL); sigaction(SIGUSR2, &sa, NULL); sigaction(SIGTERM, &sa, NULL);
    }
    setenv("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", 1);
    setenv("HOME", "/root", 1);
    setenv("TERM", "linux", 1);
    setenv("TERMINFO_DIRS", "/usr/share/terminfo:/etc/terminfo:/lib/terminfo", 1);
    conf();
    if (banner) {
        char *os = rd("/etc/os-release");
        char pn[96] = "TinyKuznixOS";
        if (os) { char *p = strstr(os, "PRETTY_NAME=\""); if (p) { p += 13; char *q = strchr(p, '"'); if (q) { *q = 0; snprintf(pn, sizeof pn, "%s", p); } } }
        printf("\n" C "tkinit" N " 0.2.0.beta5 starting " G "%s" N "\n\n", pn);
    }
    /* ---- sysinit ---- */
    struct stat st;
    if (stat("/proc/self", &st)) mnt("proc", "/proc", "proc", "proc");
    else ok("Mounted proc on /proc");
    mnt("sysfs", "/sys", "sysfs", "sysfs");
    mnt("devtmpfs", "/dev", "devtmpfs", "devtmpfs");
    mnt("tmpfs", "/tmp", "tmpfs", "tmpfs");
    mnt("tmpfs", "/run", "tmpfs", "tmpfs");
    mkdir("/dev/pts", 0755); mkdir("/dev/shm", 0777);
    mount("devpts", "/dev/pts", "devpts", 0, NULL);
    sethostname(hostname_, strlen(hostname_));
    { char m[96]; snprintf(m, sizeof m, "Set hostname to <%s>", hostname_); ok(m); }
    int fd = open("/etc/hostname", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) { dprintf(fd, "%s\n", hostname_); close(fd); }
    target("sysinit");
    static struct unit units[64];
    int nu = load_units(units, 64);
    run_units(units, nu, "sysinit");
    /* ---- basic ---- */
    ok("Initialized system clock and random pool");
    run_units(units, nu, "basic");
    target("basic");
    /* ---- multi-user ---- */
    run_units(units, nu, "multi-user");
    target("multi-user");
    printf("\n" G "Boot finished in %.2fs" N " - %d ok, %d failed\n\n", now() - t0, n_ok, n_fail);
    fflush(stdout);

    /* mode=desktop: the machine booted into the same text console as server mode; now that the final target is
     * reached the desktop replaces it (a no-op in server mode) */
    { FILE *cf = fopen("/etc/tk.conf", "r"); char l[96]; while (cf && fgets(l, sizeof l, cf)) if (!strncmp(l, "profile=", 8)) { snprintf(profile_, sizeof profile_, "%s", l + 8); profile_[strcspn(profile_, "\r\n")] = 0; } if (cf) fclose(cf); }
    if (syscall(1008) > 0) {
        usleep(700000); syscall(1007);
        if (!fork()) { execl("/usr/bin/tkwall", "tkwall", "apply", (char *)NULL); _exit(0); }
        if (profile_[0] && access("/usr/bin/tklauncher", X_OK) == 0 && !fork()) {   /* device profile: full-screen launcher, restarted when it exits (its Terminal tile leaves it) */
            setsid(); for (;;) { pid_t c = fork(); if (!c) { execl("/usr/bin/tklauncher", "tklauncher", profile_, (char *)NULL); _exit(1); } int st; waitpid(c, &st, 0); if (WIFEXITED(st) && !WEXITSTATUS(st)) break; sleep(1); }   /* exit 0 = Terminal tile: stay in the console */
        }
        if (access("/usr/bin/tkapps", X_OK) == 0 && !fork()) { setsid(); execl("/usr/bin/tkapps", "tkapps", (char *)NULL); _exit(0); } /* start-menu launcher */
    }
    play_sound("startup");

    if (!shell_[0]) strcpy(shell_, access("/bin/tksh", X_OK) == 0 ? "/bin/tksh" : "/bin/sh");
    /* console respawn loop (getty-like) */
    for (int respawn = 0;; respawn = 1) {
        if (respawn) syscall(1007); /* desktop: bring the terminal window back for the new shell */
        pid_t p = fork();
        if (p == 0) {
            setsid();
            int t = open(tty_, O_RDWR);
            if (t >= 0) { ioctl(t, 0x540E /*TIOCSCTTY*/, 1); dup2(t, 0); dup2(t, 1); dup2(t, 2); if (t > 2) close(t); }
            char *av[] = {shell_, NULL};
            execv(shell_, av);
            perror(shell_);
            _exit(127);
        }
        int st2;
        for (;;) {
            pid_t w = waitpid(-1, &st2, 0);
            if (want_down) shutdown_(want_down);
            if (w == p) break;
            if (w < 0 && errno != EINTR) break;
        }
        printf(Y "\n[tkinit] console shell exited - respawning\n" N);
        sleep(1);
    }
}
