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
#include <sys/sysinfo.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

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
static int a_touch(int c, char **v) { int rc = 0; for (int i = 1; i < c; i++) { int f = open(v[i], O_WRONLY | O_CREAT, 0644); if (f < 0) rc = err("touch", v[i]); else close(f); } return rc; }
static int a_uname(int c, char **v) { struct utsname u; uname(&u); if (c > 1 && !strcmp(v[1], "-a")) printf("%s %s %s %s %s\n", u.sysname, u.nodename, u.release, u.version, u.machine); else if (c > 1 && !strcmp(v[1], "-r")) puts(u.release); else if (c > 1 && !strcmp(v[1], "-m")) puts(u.machine); else puts(u.sysname); return 0; }
static int a_hostname(int c, char **v) { char b[64]; if (c > 1) return sethostname(v[1], strlen(v[1])) ? 1 : 0; gethostname(b, sizeof b); puts(b); return 0; }
static int a_whoami(int c, char **v) { (void)c; (void)v; puts(getuid() ? "user" : "root"); return 0; }
static int a_id(int c, char **v) { (void)c; (void)v; printf("uid=%d gid=%d\n", getuid(), getgid()); return 0; }
static int a_sleep(int c, char **v) { if (c > 1) usleep((useconds_t)(atof(v[1]) * 1e6)); return 0; }
static int a_clear(int c, char **v) { (void)c; (void)v; fputs("\033[H\033[2J\033[3J", stdout); return 0; }
static int a_sync(int c, char **v) { (void)c; (void)v; sync(); return 0; }
static int a_env(int c, char **v) { (void)c; (void)v; extern char **environ; for (char **e = environ; *e; e++) puts(*e); return 0; }
static int a_kill(int c, char **v) { int sig = SIGTERM, i = 1, rc = 0; if (c > 1 && v[1][0] == '-') { sig = atoi(v[1] + 1); i++; } for (; i < c; i++) if (kill(atoi(v[i]), sig)) rc = err("kill", v[i]); return rc; }
static int a_uptime(int c, char **v) { (void)c; (void)v; return a_cat(2, (char *[]){"cat", "/proc/uptime", 0}); }
static int a_free(int c, char **v) { (void)c; (void)v; FILE *f = fopen("/proc/meminfo", "r"); if (!f) return err("free", "/proc/meminfo"); char l[128]; while (fgets(l, sizeof l, f)) if (!strncmp(l, "Mem", 3) || !strncmp(l, "Buffers", 7) || !strncmp(l, "Cached", 6)) fputs(l, stdout); fclose(f); return 0; }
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
static int a_head(int c, char **v) { int n = 10, i = 1; if (c > 2 && !strcmp(v[1], "-n")) { n = atoi(v[2]); i = 3; } FILE *f = i < c ? fopen(v[i], "r") : stdin; if (!f) return err("head", v[i]); char l[2048]; while (n-- > 0 && fgets(l, sizeof l, f)) fputs(l, stdout); return 0; }
static int a_wc(int c, char **v) { FILE *f = c > 1 ? fopen(v[1], "r") : stdin; if (!f) return err("wc", v[1]); long l = 0, w = 0, b = 0; int ch, in = 0; while ((ch = fgetc(f)) != EOF) { b++; if (ch == '\n') l++; if (ch == ' ' || ch == '\n' || ch == '\t') in = 0; else if (!in) { in = 1; w++; } } printf("%ld %ld %ld\n", l, w, b); return 0; }
static int a_grep(int c, char **v) { if (c < 2) return 2; FILE *f = c > 2 ? fopen(v[2], "r") : stdin; if (!f) return err("grep", v[2]); char l[4096]; int m = 0; while (fgets(l, sizeof l, f)) if (strstr(l, v[1])) { fputs(l, stdout); m = 1; } return !m; }
static int a_stat(int c, char **v) { struct stat st; if (c < 2 || stat(v[1], &st)) return err("stat", c > 1 ? v[1] : ""); printf("size=%lld mode=%o nlink=%d uid=%d gid=%d\n", (long long)st.st_size, st.st_mode, (int)st.st_nlink, st.st_uid, st.st_gid); return 0; }
static int a_date(int c, char **v) { (void)c; (void)v; time_t t = time(NULL); struct tm *tm = gmtime(&t); char b[64]; strftime(b, sizeof b, "%a %b %e %H:%M:%S UTC %Y", tm); puts(b); return 0; }
static int a_reboot(int c, char **v) { (void)c; (void)v; sync(); if (getpid() != 1 && !kill(1, SIGINT)) return 0; return reboot(RB_AUTOBOOT); }
static int a_poweroff(int c, char **v) { (void)c; (void)v; sync(); if (getpid() != 1 && !kill(1, SIGUSR1)) return 0; return reboot(RB_POWER_OFF); }
static int a_dmesg(int c, char **v) { (void)c; (void)v; puts("dmesg: kernel log goes to the serial console / boot screen"); return 0; }

static const struct { const char *n; int (*f)(int, char **); } T[] = {
    {"cat", a_cat}, {"echo", a_echo}, {"true", a_true}, {"false", a_false}, {"pwd", a_pwd}, {"mkdir", a_mkdir}, {"rmdir", a_rmdir}, {"rm", a_rm}, {"cp", a_cp}, {"mv", a_mv}, {"ln", a_ln},
    {"touch", a_touch}, {"uname", a_uname}, {"hostname", a_hostname}, {"whoami", a_whoami}, {"id", a_id}, {"sleep", a_sleep}, {"clear", a_clear}, {"sync", a_sync}, {"env", a_env}, {"kill", a_kill},
    {"uptime", a_uptime}, {"free", a_free}, {"mount", a_mount}, {"ps", a_ps}, {"ls", a_ls}, {"head", a_head}, {"wc", a_wc}, {"grep", a_grep}, {"stat", a_stat}, {"date", a_date},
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
