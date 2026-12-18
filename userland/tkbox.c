/* tkbox - tiny multi-call coreutils for the built-in rootfs (invoke as tkbox APPLET ... or via a symlink named after the applet) */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/time.h>

static int err(const char *w, const char *f) { fprintf(stderr, "%s: %s: %s\n", w, f, strerror(errno)); return 1; }
static int copyfd(int in, int out) { char b[8192]; ssize_t n; while ((n = read(in, b, sizeof b)) > 0) if (write(out, b, n) != n) return 1; return n < 0; }

static int a_cat(int c, char **v) { int rc = 0; if (c < 2) return copyfd(0, 1); for (int i = 1; i < c; i++) { int f = !strcmp(v[i], "-") ? 0 : open(v[i], O_RDONLY); if (f < 0) { rc = err("cat", v[i]); continue; } copyfd(f, 1); if (f) close(f); } return rc; }
static int a_echo(int c, char **v) { int i = 1, nl = 1; if (c > 1 && !strcmp(v[1], "-n")) { nl = 0; i++; } for (; i < c; i++) { fputs(v[i], stdout); if (i < c - 1) putchar(' '); } if (nl) putchar('\n'); return 0; }
static int a_true(int c, char **v) { (void)c; (void)v; return 0; }
static int a_false(int c, char **v) { (void)c; (void)v; return 1; }
static int a_pwd(int c, char **v) { (void)c; (void)v; char b[1024]; if (!getcwd(b, sizeof b)) return err("pwd", "."); puts(b); return 0; }
static int a_mkdir(int c, char **v) { int p = 0, rc = 0, i = 1; if (c > 1 && !strcmp(v[1], "-p")) { p = 1; i++; } for (; i < c; i++) { if (p) { char t[512]; snprintf(t, sizeof t, "%s", v[i]); for (char *s = t + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(t, 0755); *s = '/'; } if (mkdir(t, 0755) && errno != EEXIST) rc = err("mkdir", v[i]); } else if (mkdir(v[i], 0755)) rc = err("mkdir", v[i]); } return rc; }
static int a_rmdir(int c, char **v) { int rc = 0; for (int i = 1; i < c; i++) if (rmdir(v[i])) rc = err("rmdir", v[i]); return rc; }
static int rmr(const char *p, int force) {
    struct stat st;
    if (lstat(p, &st)) return force && errno == ENOENT ? 0 : err("rm", p);
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(p); struct dirent *e;
        if (!d) return err("rm", p);
        while ((e = readdir(d))) { if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue; char t[1024]; snprintf(t, sizeof t, "%s/%s", p, e->d_name); rmr(t, force); }
        closedir(d);
        return rmdir(p) ? err("rm", p) : 0;
    }
    return unlink(p) ? err("rm", p) : 0;
}
static int a_rm(int c, char **v) { int r = 0, f = 0, rc = 0, i = 1; for (; i < c && v[i][0] == '-'; i++) { if (strchr(v[i], 'r') || strchr(v[i], 'R')) r = 1; if (strchr(v[i], 'f')) f = 1; } for (; i < c; i++) { if (r) rc |= rmr(v[i], f); else if (unlink(v[i]) && !(f && errno == ENOENT)) rc = err("rm", v[i]); } return rc; }
static int cpfile(const char *s, const char *d) {
    int i = open(s, O_RDONLY); if (i < 0) return err("cp", s);
    struct stat st; fstat(i, &st);
    int o = open(d, O_WRONLY | O_CREAT | O_TRUNC, st.st_mode & 0777); if (o < 0) { close(i); return err("cp", d); }
    int r = copyfd(i, o); close(i); close(o); return r;
}
static int cpmv(int c, char **v, int mv) {
    int i = 1; while (i < c && v[i][0] == '-' && v[i][1]) i++;
    if (c - i < 2) { fprintf(stderr, "usage: %s SRC... DST\n", mv ? "mv" : "cp"); return 1; }
    const char *dst = v[c - 1]; struct stat st; int isd = !stat(dst, &st) && S_ISDIR(st.st_mode), rc = 0;
    for (; i < c - 1; i++) {
        char t[1024]; const char *d = dst;
        if (isd) { const char *b = strrchr(v[i], '/'); snprintf(t, sizeof t, "%s/%s", dst, b ? b + 1 : v[i]); d = t; }
        if (mv) { if (rename(v[i], d)) rc = err("mv", v[i]); } else rc |= cpfile(v[i], d);
    }
    return rc;
}
static int a_cp(int c, char **v) { return cpmv(c, v, 0); }
static int a_mv(int c, char **v) { return cpmv(c, v, 1); }
static int a_ln(int c, char **v) { int s = c > 1 && !strcmp(v[1], "-s"); if (c - s < 3) return 1; return (s ? symlink(v[2], v[3]) : link(v[1], v[2])) ? err("ln", v[c - 1]) : 0; }
static int a_chmod(int c, char **v) { if (c < 3) { fprintf(stderr, "usage: chmod OCTAL|+x|-x FILE...\n"); return 1; } int rc = 0; for (int i = 2; i < c; i++) { struct stat st; if (stat(v[i], &st)) { rc = err("chmod", v[i]); continue; } mode_t m; if (!strcmp(v[1], "+x")) m = st.st_mode | 0111; else if (!strcmp(v[1], "-x")) m = st.st_mode & ~(mode_t)0111; else m = (mode_t)strtoul(v[1], NULL, 8); if (chmod(v[i], m & 07777)) rc = err("chmod", v[i]); } return rc; }
static int a_touch(int c, char **v) { int rc = 0; for (int i = 1; i < c; i++) { int f = open(v[i], O_WRONLY | O_CREAT, 0644); if (f < 0) rc = err("touch", v[i]); else close(f); } return rc; }
static int a_uname(int c, char **v) { struct utsname u; uname(&u); if (c > 1 && !strcmp(v[1], "-a")) printf("%s %s %s %s %s\n", u.sysname, u.nodename, u.release, u.version, u.machine); else if (c > 1 && !strcmp(v[1], "-r")) puts(u.release); else if (c > 1 && !strcmp(v[1], "-m")) puts(u.machine); else puts(u.sysname); return 0; }
static int a_hostname(int c, char **v) { char b[64]; if (c > 1) return sethostname(v[1], strlen(v[1])) ? 1 : 0; gethostname(b, sizeof b); puts(b); return 0; }
static int a_whoami(int c, char **v) { (void)c; (void)v; puts(getuid() ? "user" : "root"); return 0; }
static int a_id(int c, char **v) { (void)c; (void)v; printf("uid=%d gid=%d\n", getuid(), getgid()); return 0; }
static int a_sleep(int c, char **v) { if (c > 1) usleep((useconds_t)(atof(v[1]) * 1e6)); return 0; }
static int a_clear(int c, char **v) { (void)c; (void)v; fputs("\033[H\033[2J\033[3J", stdout); fflush(stdout); return 0; }
static int a_sync(int c, char **v) { (void)c; (void)v; sync(); return 0; }
static int a_env(int c, char **v) { (void)c; (void)v; extern char **environ; for (char **e = environ; *e; e++) puts(*e); return 0; }
static int a_kill(int c, char **v) { int sig = SIGTERM, i = 1, rc = 0; if (c > 1 && v[1][0] == '-') { sig = atoi(v[1] + 1); i++; } for (; i < c; i++) if (kill(atoi(v[i]), sig)) rc = err("kill", v[i]); return rc; }
static int a_uptime(int c, char **v) { (void)c; (void)v; return a_cat(2, (char *[]){"cat", "/proc/uptime", 0}); }
static unsigned long long meminfo_kb(const char *key) {
    FILE *f = fopen("/proc/meminfo", "r"); if (!f) return 0;
    char l[128]; unsigned long long v = 0; size_t kl = strlen(key);
    while (fgets(l, sizeof l, f)) if (!strncmp(l, key, kl) && l[kl] == ':') { v = strtoull(l + kl + 1, NULL, 10); break; }
    fclose(f); return v;
}
static void hsize(char *o, size_t n, unsigned long long kb) {
    if (kb >= 1048576) snprintf(o, n, "%.1fG", kb / 1048576.0); else if (kb >= 1024) snprintf(o, n, "%.1fM", kb / 1024.0); else snprintf(o, n, "%lluK", kb);
}
static int a_free(int c, char **v) {
    int unit = 1; /* 0 = bytes, 1 = KiB, 2 = MiB, 3 = human */
    for (int i = 1; i < c; i++) { if (!strcmp(v[i], "-b")) unit = 0; else if (!strcmp(v[i], "-k")) unit = 1; else if (!strcmp(v[i], "-m")) unit = 2; else if (!strcmp(v[i], "-h")) unit = 3; }
    unsigned long long tot = meminfo_kb("MemTotal"), fr = meminfo_kb("MemFree"), av = meminfo_kb("MemAvailable"), sh = meminfo_kb("Shmem"), bc = meminfo_kb("Buffers") + meminfo_kb("Cached");
    unsigned long long used = tot > fr + bc ? tot - fr - bc : 0;
    unsigned long long vals[6] = {tot, used, fr, sh, bc, av};
    char cell[6][16];
    for (int i = 0; i < 6; i++) {
        if (unit == 0) snprintf(cell[i], 16, "%llu", vals[i] * 1024); else if (unit == 1) snprintf(cell[i], 16, "%llu", vals[i]);
        else if (unit == 2) snprintf(cell[i], 16, "%llu", vals[i] / 1024); else hsize(cell[i], 16, vals[i]);
    }
    printf("%-8s%12s%12s%12s%12s%12s%12s\n", "", "total", "used", "free", "shared", "buff/cache", "available");
    printf("%-8s%12s%12s%12s%12s%12s%12s\n", "Mem:", cell[0], cell[1], cell[2], cell[3], cell[4], cell[5]);
    printf("%-8s%12d%12d%12d\n", "Swap:", 0, 0, 0);
    return 0;
}
static int a_df(int c, char **v) {
    int human = 0;
    for (int i = 1; i < c; i++) if (!strcmp(v[i], "-h")) human = 1;
    printf("%-14s%12s%12s%12s %s %s\n", "Filesystem", human ? "Size" : "1K-blocks", "Used", "Available", "Use%", "Mounted on");
    FILE *f = fopen("/proc/mounts", "r"); if (!f) return err("df", "/proc/mounts");
    char l[256];
    while (fgets(l, sizeof l, f)) {
        char dev[64], mnt[128], type[32];
        if (sscanf(l, "%63s %127s %31s", dev, mnt, type) != 3) continue;
        if (strcmp(type, "tmpfs") && strcmp(type, "rootfs") && strcmp(type, "ramfs") && strcmp(type, "devtmpfs")) continue;
        struct statvfs s;
        if (statvfs(mnt, &s)) continue;
        unsigned long long bs = s.f_frsize ? s.f_frsize : s.f_bsize, tot = s.f_blocks * bs / 1024, fr = s.f_bavail * bs / 1024, used = tot - s.f_bfree * bs / 1024;
        char a[16], b[16], d[16];
        if (human) { hsize(a, 16, tot); hsize(b, 16, used); hsize(d, 16, fr); } else { snprintf(a, 16, "%llu", tot); snprintf(b, 16, "%llu", used); snprintf(d, 16, "%llu", fr); }
        printf("%-14s%12s%12s%12s %3llu%% %s\n", dev, a, b, d, tot ? (used * 100 + tot - 1) / tot : 0, mnt);
    }
    fclose(f);
    return 0;
}
static int a_mount(int c, char **v) { if (c == 1) return a_cat(2, (char *[]){"cat", "/proc/mounts", 0}); if (c >= 4 && !strcmp(v[1], "-t")) return mount(v[2], v[c - 1], v[2], 0, NULL) ? err("mount", v[c - 1]) : 0; return 1; }
static int a_ps(int c, char **v) {
    (void)c; (void)v; DIR *d = opendir("/proc"); struct dirent *e; printf("  PID STAT COMMAND\n");
    while ((e = readdir(d))) { if (e->d_name[0] < '0' || e->d_name[0] > '9') continue; char p[64], b[256]; snprintf(p, sizeof p, "/proc/%s/stat", e->d_name); FILE *f = fopen(p, "r"); if (!f) continue; if (fgets(b, sizeof b, f)) { char *o = strchr(b, '('), *cl = strrchr(b, ')'); if (o && cl) { *cl = 0; printf("%5s    %c %s\n", e->d_name, cl[2], o + 1); } } fclose(f); }
    closedir(d); return 0;
}
static int lscmp(const void *a, const void *b) { return strcmp(*(char **)a, *(char **)b); }
static void ls1(const char *dir, const char *name, int l) {
    if (!l) { puts(name); return; }
    char p[1024]; snprintf(p, sizeof p, "%s/%s", dir, name); struct stat st;
    if (lstat(p, &st)) { printf("?????????? %s\n", name); return; }
    char m[11] = "----------"; m[0] = S_ISDIR(st.st_mode) ? 'd' : S_ISLNK(st.st_mode) ? 'l' : S_ISCHR(st.st_mode) ? 'c' : S_ISBLK(st.st_mode) ? 'b' : S_ISFIFO(st.st_mode) ? 'p' : '-';
    for (int i = 0; i < 9; i++) if (st.st_mode & (0400 >> i)) m[1 + i] = "rwx"[i % 3];
    printf("%s %2d %5d %5d %8lld %s", m, (int)st.st_nlink, st.st_uid, st.st_gid, (long long)st.st_size, name);
    if (S_ISLNK(st.st_mode)) { char t[256]; ssize_t n = readlink(p, t, sizeof t - 1); if (n > 0) { t[n] = 0; printf(" -> %s", t); } }
    putchar('\n');
}
static int a_ls(int c, char **v) {
    int l = 0, all = 0, i = 1, rc = 0;
    for (; i < c && v[i][0] == '-' && v[i][1]; i++) { if (strchr(v[i], 'l')) l = 1; if (strchr(v[i], 'a')) all = 1; }
    char *dflt[] = {"."}; char **t = i < c ? v + i : dflt; int n = i < c ? c - i : 1;
    for (int k = 0; k < n; k++) {
        struct stat st;
        if (stat(t[k], &st)) { rc = err("ls", t[k]); continue; }
        if (!S_ISDIR(st.st_mode)) { ls1(".", t[k], l); continue; }
        if (n > 1) printf("%s:\n", t[k]);
        DIR *d = opendir(t[k]); if (!d) { rc = err("ls", t[k]); continue; }
        char *names[2048]; int cnt = 0; struct dirent *e;
        while ((e = readdir(d)) && cnt < 2048) if (all || e->d_name[0] != '.') names[cnt++] = strdup(e->d_name);
        closedir(d); qsort(names, cnt, sizeof *names, lscmp);
        for (int j = 0; j < cnt; j++) { ls1(t[k], names[j], l); free(names[j]); }
    }
    return rc;
}
static int a_sum(int c, char **v) { FILE *f = c > 1 ? fopen(v[1], "rb") : stdin; if (!f) return err("sum", v[1]); unsigned h = 2166136261u; int ch; long n = 0; while ((ch = fgetc(f)) != EOF) { h = (h ^ (unsigned)ch) * 16777619u; n++; } printf("%08x %ld\n", h, n); return 0; }
static int a_head(int c, char **v) { int n = 10, i = 1; if (c > 2 && !strcmp(v[1], "-n")) { n = atoi(v[2]); i = 3; } FILE *f = i < c ? fopen(v[i], "r") : stdin; if (!f) return err("head", v[i]); char l[2048]; while (n-- > 0 && fgets(l, sizeof l, f)) fputs(l, stdout); return 0; }
static int a_wc(int c, char **v) { FILE *f = c > 1 ? fopen(v[1], "r") : stdin; if (!f) return err("wc", v[1]); long l = 0, w = 0, b = 0; int ch, in = 0; while ((ch = fgetc(f)) != EOF) { b++; if (ch == '\n') l++; if (ch == ' ' || ch == '\n' || ch == '\t') in = 0; else if (!in) { in = 1; w++; } } printf("%ld %ld %ld\n", l, w, b); return 0; }
static int a_grep(int c, char **v) { if (c < 2) return 2; FILE *f = c > 2 ? fopen(v[2], "r") : stdin; if (!f) return err("grep", v[2]); char l[4096]; int m = 0; while (fgets(l, sizeof l, f)) if (strstr(l, v[1])) { fputs(l, stdout); m = 1; } return !m; }
static int a_stat(int c, char **v) { struct stat st; if (c < 2 || stat(v[1], &st)) return err("stat", c > 1 ? v[1] : ""); printf("size=%lld mode=%o nlink=%d uid=%d gid=%d\n", (long long)st.st_size, st.st_mode, (int)st.st_nlink, st.st_uid, st.st_gid); return 0; }
static int a_date(int c, char **v) { (void)c; (void)v; time_t t = time(NULL); struct tm *tm = gmtime(&t); char b[64]; strftime(b, sizeof b, "%a %b %e %H:%M:%S UTC %Y", tm); puts(b); return 0; }
static int a_reboot(int c, char **v) { (void)c; (void)v; sync(); if (getpid() != 1 && !kill(1, SIGINT)) return 0; return reboot(RB_AUTOBOOT); }
static int a_poweroff(int c, char **v) { (void)c; (void)v; sync(); if (getpid() != 1 && !kill(1, SIGUSR1)) return 0; return reboot(RB_POWER_OFF); }
static int a_dmesg(int c, char **v) { (void)c; (void)v; puts("dmesg: kernel log goes to the serial console / boot screen"); return 0; }


/* ---------------- networking applets ---------------- */
struct net_info { unsigned char mac[6], up, pad; unsigned ip, mask, gw, dns; char name[8]; unsigned long long rx_pkts, tx_pkts, rx_bytes, tx_bytes; };
static int a_ifconfig(int c, char **v) {
    struct net_info n;
    int quiet = c > 1 && !strcmp(v[1], "-q");
    if (syscall(1006, &n) != 0 || !n.name[0]) { if (!quiet) puts("no network interface"); return 1; }
    if (quiet) return n.up ? 0 : 1;
    char ip[16], mk[16], gw[16], dn[16];
    inet_ntop(AF_INET, &n.ip, ip, sizeof ip); inet_ntop(AF_INET, &n.mask, mk, sizeof mk);
    inet_ntop(AF_INET, &n.gw, gw, sizeof gw); inet_ntop(AF_INET, &n.dns, dn, sizeof dn);
    printf("%s: %s\n  hwaddr %02x:%02x:%02x:%02x:%02x:%02x\n  inet %s  netmask %s\n  gateway %s  dns %s\n  RX packets %llu bytes %llu  TX packets %llu bytes %llu\n",
           n.name, n.up ? "UP" : "DOWN", n.mac[0], n.mac[1], n.mac[2], n.mac[3], n.mac[4], n.mac[5], ip, mk, gw, dn,
           n.rx_pkts, n.rx_bytes, n.tx_pkts, n.tx_bytes);
    printf("lo: UP\n  inet 127.0.0.1  netmask 255.0.0.0\n");
    return 0;
}
/* dhcp: (re)configure the current NIC, e.g. after plugging in a phone with USB tethering (syscall 1011) */
static int a_dhcp(int c, char **v) {
    (void)c; (void)v;
    long r = syscall(1011);
    if (r != 0) { puts(errno == ENODEV ? "dhcp: no network interface (plug in a USB tethering phone or adapter first)" : "dhcp: failed"); return 1; }
    struct net_info n;
    if (syscall(1006, &n) != 0) return 1;
    char dn[16]; unsigned d = n.dns ? n.dns : n.gw;
    inet_ntop(AF_INET, &d, dn, sizeof dn);
    FILE *f = fopen("/etc/resolv.conf", "w");
    if (f) { fprintf(f, "nameserver %s\n", dn); fclose(f); }
    char *av[] = {"ifconfig", NULL};
    return a_ifconfig(1, av);
}
static int resolve(const char *host, struct in_addr *out) {
    struct addrinfo hints = {0}, *res;
    hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
    int r = getaddrinfo(host, NULL, &hints, &res);
    if (r) return r;
    *out = ((struct sockaddr_in *)res->ai_addr)->sin_addr;
    freeaddrinfo(res);
    return 0;
}
static int a_nslookup(int c, char **v) {
    if (c < 2) return 1;
    struct in_addr a;
    int r = resolve(v[1], &a);
    if (r) { fprintf(stderr, "nslookup: %s: %s\n", v[1], gai_strerror(r)); return 1; }
    char b[16]; inet_ntop(AF_INET, &a, b, sizeof b);
    printf("Name:    %s\nAddress: %s\n", v[1], b);
    return 0;
}
static double nowms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000.0 + t.tv_nsec / 1e6; }
static unsigned short icsum(const void *d, int n) { const unsigned char *p = d; unsigned s = 0; for (; n > 1; n -= 2, p += 2) s += (p[0] << 8) | p[1]; if (n) s += p[0] << 8; while (s >> 16) s = (s & 0xFFFF) + (s >> 16); return htons((unsigned short)~s); }
static int a_ping(int c, char **v) {
    int count = 4, i = 1;
    if (c > 2 && !strcmp(v[1], "-c")) { count = atoi(v[2]); i = 3; }
    if (i >= c) { fprintf(stderr, "usage: ping [-c N] HOST\n"); return 1; }
    struct in_addr a;
    if (resolve(v[i], &a)) { fprintf(stderr, "ping: bad address '%s'\n", v[i]); return 1; }
    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP);
    if (s < 0) { perror("ping: socket"); return 1; }
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_addr = a};
    char ab[16]; inet_ntop(AF_INET, &a, ab, sizeof ab);
    printf("PING %s (%s): 56 data bytes\n", v[i], ab);
    int got = 0;
    for (int n = 0; n < count; n++) {
        unsigned char pkt[64] = {8, 0, 0, 0, 0, 0, (unsigned char)(n >> 8), (unsigned char)n};
        for (int k = 8; k < 64; k++) pkt[k] = (unsigned char)k;
        unsigned short cs = icsum(pkt, 64); memcpy(pkt + 2, &cs, 2);
        double t0 = nowms();
        sendto(s, pkt, 64, 0, (struct sockaddr *)&to, sizeof to);
        struct pollfd pf = {s, POLLIN, 0};
        while (poll(&pf, 1, (int)(1000 - (nowms() - t0))) > 0) {
            unsigned char r[128];
            int l = recv(s, r, sizeof r, 0);
            if (l >= 8 && r[0] == 0 && ((r[6] << 8) | r[7]) == n) { printf("64 bytes from %s: icmp_seq=%d time=%.1f ms\n", ab, n, nowms() - t0); got++; break; }
        }
        if (n < count - 1) usleep(500000);
    }
    printf("--- %s ping statistics ---\n%d packets transmitted, %d received\n", v[i], count, got);
    close(s);
    return got ? 0 : 1;
}
static int g_udp;
static int dial(const char *host, int port) {
    struct in_addr a;
    if (resolve(host, &a)) { fprintf(stderr, "cannot resolve %s\n", host); return -1; }
    int s = socket(AF_INET, g_udp ? SOCK_DGRAM : SOCK_STREAM, 0);
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(port), .sin_addr = a};
    if (connect(s, (struct sockaddr *)&to, sizeof to)) { perror("connect"); close(s); return -1; }
    return s;
}
static int a_wget(int c, char **v) {
    const char *out = NULL, *url = NULL;
    for (int i = 1; i < c; i++) { if (!strcmp(v[i], "-O") && i + 1 < c) out = v[++i]; else if (!strcmp(v[i], "-q")) {} else url = v[i]; }
    if (!url || strncmp(url, "http://", 7)) { fprintf(stderr, "usage: wget [-O FILE|-] http://host[:port]/path   (https is not supported)\n"); return 1; }
    char host[128], path[512] = "/"; int port = 80;
    const char *p = url + 7, *sl = strchr(p, '/');
    size_t hl = sl ? (size_t)(sl - p) : strlen(p);
    if (hl >= sizeof host) return 1;
    memcpy(host, p, hl); host[hl] = 0;
    if (sl) snprintf(path, sizeof path, "%s", sl);
    char *col = strchr(host, ':'); if (col) { *col = 0; port = atoi(col + 1); }
    int s = dial(host, port);
    if (s < 0) return 1;
    char req[800];
    int n = snprintf(req, sizeof req, "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: tkbox-wget\r\nConnection: close\r\n\r\n", path, host);
    write(s, req, n);
    int fd = (out && strcmp(out, "-")) ? open(out, O_WRONLY | O_CREAT | O_TRUNC, 0644) : 1;
    if (fd < 0) { perror(out); return 1; }
    char buf[4096], hdr[8192]; int hn = 0, body = 0, status = 0; ssize_t r;
    while ((r = read(s, buf, sizeof buf)) > 0) {
        if (body) { write(fd, buf, r); continue; }
        if (hn + r < (int)sizeof hdr) { memcpy(hdr + hn, buf, r); hn += (int)r; hdr[hn] = 0; }
        char *e = strstr(hdr, "\r\n\r\n");
        if (e) { body = 1; sscanf(hdr, "HTTP/%*s %d", &status); int off = (int)(e + 4 - hdr); if (hn > off) write(fd, hdr + off, hn - off); }
    }
    if (fd > 2) close(fd);
    close(s);
    if (status && status != 200) { fprintf(stderr, "wget: server returned %d\n", status); return 1; }
    return body ? 0 : 1;
}
static int a_nc(int c, char **v) {
    if (c > 1 && !strcmp(v[1], "-u")) { g_udp = 1; c--; v++; }
    int listen_ = c > 2 && !strcmp(v[1], "-l"), s;
    if (listen_) {
        int l = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in me = {.sin_family = AF_INET, .sin_port = htons(atoi(v[2]))};
        if (bind(l, (struct sockaddr *)&me, sizeof me) || listen(l, 4)) { perror("nc"); return 1; }
        s = accept(l, NULL, NULL);
    } else { if (c < 3) return 1; s = dial(v[1], atoi(v[2])); }
    if (s < 0) return 1;
    struct pollfd pf[2] = {{0, POLLIN, 0}, {s, POLLIN, 0}};
    char b[2048];
    for (;;) {
        int pr = poll(pf, 2, g_udp && pf[0].fd < 0 ? 2000 : -1);
        if (pr <= 0) break;
        if (pf[0].fd >= 0 && (pf[0].revents & (POLLIN | POLLHUP))) { int n = read(0, b, sizeof b); if (n <= 0) { shutdown(s, SHUT_WR); pf[0].fd = -1; } else write(s, b, n); }
        if (pf[1].revents & (POLLIN | POLLHUP)) { int n = read(s, b, sizeof b); if (n <= 0) break; write(1, b, n); }
    }
    close(s);
    return 0;
}

static const struct { const char *n; int (*f)(int, char **); } T[] = {
    {"ifconfig", a_ifconfig}, {"dhcp", a_dhcp}, {"nslookup", a_nslookup}, {"ping", a_ping}, {"wget", a_wget}, {"nc", a_nc},
    {"cat", a_cat}, {"sum", a_sum}, {"echo", a_echo}, {"true", a_true}, {"false", a_false}, {"pwd", a_pwd}, {"mkdir", a_mkdir}, {"rmdir", a_rmdir}, {"rm", a_rm}, {"cp", a_cp}, {"mv", a_mv}, {"ln", a_ln},
    {"touch", a_touch}, {"chmod", a_chmod}, {"uname", a_uname}, {"hostname", a_hostname}, {"whoami", a_whoami}, {"id", a_id}, {"sleep", a_sleep}, {"clear", a_clear}, {"sync", a_sync}, {"env", a_env}, {"kill", a_kill},
    {"uptime", a_uptime}, {"free", a_free}, {"df", a_df}, {"mount", a_mount}, {"ps", a_ps}, {"ls", a_ls}, {"head", a_head}, {"wc", a_wc}, {"grep", a_grep}, {"stat", a_stat}, {"date", a_date},
    {"reboot", a_reboot}, {"poweroff", a_poweroff}, {"halt", a_poweroff}, {"dmesg", a_dmesg},
};

int main(int c, char **v) {
    const char *me = strrchr(v[0], '/'); me = me ? me + 1 : v[0];
    if (!strcmp(me, "tkbox")) {
        if (c < 2 || !strcmp(v[1], "--list")) { for (unsigned i = 0; i < sizeof T / sizeof *T; i++) puts(T[i].n); return 0; }
        c--; v++; me = v[0];
    }
    for (unsigned i = 0; i < sizeof T / sizeof *T; i++) if (!strcmp(T[i].n, me)) return T[i].f(c, v);
    fprintf(stderr, "tkbox: unknown applet '%s'\n", me);
    return 127;
}
