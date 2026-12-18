/* tkapps - desktop application menu daemon. Reads freedesktop .desktop files from /usr/share/applications,
 * /usr/local/share/applications, ~/.local/share/applications, $XDG_DATA_HOME / $XDG_DATA_DIRS, flatpak and snap export dirs,
 * gives the names to the desktop's start menu (syscall 1012) and starts whatever the user picks (syscall 1013).
 * Native TinyKuznixOS tools are always listed. With /usr/bin/tkx (Alpine editions) graphical Linux programs are started
 * through an X server on the framebuffer; terminal programs are typed into the desktop terminal (TIOCSTI). */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAXAPP 64
struct app { char name[40], exec[400], id[96]; int term, native; };
static struct app apps[MAXAPP + 8]; static int napps;

static const char *natives[][3] = { /* name, command, terminal */
    {"Settings", "tksettings", "0"}, {"Install TinyKuznixOS (GUI)", "tkinstgui", "0"},
    {"System information", "tkfetch", "1"}, {"Next wallpaper", "tkwall next", "1"}, {"Install TinyKuznixOS", "tkinstall", "1"},
    {"Update TinyKuznixOS", "tkupdate", "1"}, {"Play startup sound", "tkplay /usr/share/sounds/startup.wav", "1"},
};
static void add(const char *id, const char *name, const char *exec, int term, int native) {
    if (napps >= MAXAPP || !*name || !*exec) return;
    for (int i = 0; i < napps; i++) if (!strcmp(apps[i].id, id)) return; /* earlier directory wins (user overrides system) */
    struct app *a = &apps[napps++];
    snprintf(a->id, sizeof a->id, "%s", id); snprintf(a->name, sizeof a->name, "%s", name);
    snprintf(a->exec, sizeof a->exec, "%s", exec); a->term = term; a->native = native;
}
static int truthy(const char *v) { return !strcmp(v, "true") || !strcmp(v, "1"); }
static int in_path(const char *cmd) {
    if (strchr(cmd, '/')) return access(cmd, X_OK) == 0;
    const char *p = getenv("PATH"); if (!p) p = "/usr/local/bin:/usr/bin:/bin";
    char t[300];
    while (*p) { size_t n = strcspn(p, ":"); snprintf(t, sizeof t, "%.*s/%s", (int)n, p, cmd); if (!access(t, X_OK)) return 1; p += n; if (*p) p++; }
    return 0;
}
static void clean_exec(char *e) { /* drop field codes %f %F %u %U %i %c %k, keep %% */
    char *o = e;
    for (char *s = e; *s; s++) {
        if (*s == '%' && s[1]) { s++; if (*s == '%') *o++ = '%'; continue; }
        *o++ = *s;
    }
    *o = 0;
    while (o > e && o[-1] == ' ') *--o = 0;
}
static void parse(const char *path, const char *id) {
    FILE *f = fopen(path, "r"); if (!f) return;
    char line[600], name[80] = "", exec[400] = "", tryexec[200] = "", type[32] = "Application";
    int in = 0, term = 0, hide = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] == '[') { in = !strcmp(line, "[Desktop Entry]"); continue; }
        if (!in) continue;
        char *eq = strchr(line, '='); if (!eq) continue;
        *eq = 0; const char *k = line, *v = eq + 1;
        if (!strcmp(k, "Name")) snprintf(name, sizeof name, "%s", v);
        else if (!strcmp(k, "Exec")) snprintf(exec, sizeof exec, "%s", v);
        else if (!strcmp(k, "TryExec")) snprintf(tryexec, sizeof tryexec, "%s", v);
        else if (!strcmp(k, "Type")) snprintf(type, sizeof type, "%s", v);
        else if (!strcmp(k, "Terminal")) term = truthy(v);
        else if (!strcmp(k, "NoDisplay") || !strcmp(k, "Hidden")) { if (truthy(v)) hide = 1; }
    }
    fclose(f);
    if (hide || strcmp(type, "Application") || (tryexec[0] && !in_path(tryexec))) return;
    clean_exec(exec);
    add(id, name, exec, term, 0);
}
static void scan_dir(const char *base) {
    char dir[300]; snprintf(dir, sizeof dir, "%s/applications", base);
    DIR *d = opendir(dir); if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        size_t l = strlen(e->d_name);
        if (l < 9 || strcmp(e->d_name + l - 8, ".desktop")) continue;
        char p[400]; snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        parse(p, e->d_name);
    }
    closedir(d);
}
static int cmp(const void *a, const void *b) { return strcasecmp(((const struct app *)a)->name, ((const struct app *)b)->name); }
static void rescan(void) {
    napps = 0;
    const char *home = getenv("HOME"); if (!home) home = "/root";
    char b[300];
    const char *xh = getenv("XDG_DATA_HOME");
    if (xh && *xh) scan_dir(xh);
    snprintf(b, sizeof b, "%s/.local/share", home); scan_dir(b);
    snprintf(b, sizeof b, "%s/.local/share/flatpak/exports/share", home); scan_dir(b);
    const char *xd = getenv("XDG_DATA_DIRS"); if (!xd || !*xd) xd = "/usr/local/share:/usr/share";
    char dirs[600]; snprintf(dirs, sizeof dirs, "%s", xd);
    for (char *s = strtok(dirs, ":"); s; s = strtok(NULL, ":")) scan_dir(s);
    scan_dir("/usr/local/share"); scan_dir("/usr/share");
    scan_dir("/var/lib/flatpak/exports/share"); scan_dir("/var/lib/snapd/desktop"); scan_dir("/opt/share");
    qsort(apps, (size_t)napps, sizeof *apps, cmp);
    int k = napps; /* native tools first */
    if (k > MAXAPP - (int)(sizeof natives / sizeof *natives)) k = MAXAPP - (int)(sizeof natives / sizeof *natives);
    memmove(apps + (sizeof natives / sizeof *natives), apps, (size_t)k * sizeof *apps);
    int m = 0; napps = 0;
    for (unsigned i = 0; i < sizeof natives / sizeof *natives && m < MAXAPP; i++, m++) {
        struct app *a = &apps[i]; memset(a, 0, sizeof *a);
        snprintf(a->name, sizeof a->name, "%s", natives[i][0]); snprintf(a->exec, sizeof a->exec, "%s", natives[i][1]);
        snprintf(a->id, sizeof a->id, "tk-native-%u", i); a->term = natives[i][2][0] == '1'; a->native = 1;
    }
    napps = m + k; if (napps > MAXAPP) napps = MAXAPP;
}
static void publish(void) {
    char buf[4000]; size_t n = 0;
    for (int i = 0; i < napps; i++) { size_t l = strlen(apps[i].name) + 1; if (n + l > sizeof buf) break; memcpy(buf + n, apps[i].name, l); n += l; }
    syscall(1012, buf, (long)n);
}
static void launch(struct app *a) {
    if (a->term) { /* type the command into the desktop terminal */
        int t = open("/dev/console", O_RDWR); if (t < 0) return;
        char cmd[420]; snprintf(cmd, sizeof cmd, "%s\n", a->exec);
        for (char *c = cmd; *c; c++) ioctl(t, 0x5412, c);
        close(t); return;
    }
    pid_t p = fork();
    if (p) return;
    setsid();
    int z = open("/dev/null", O_RDWR); if (z >= 0) { dup2(z, 0); dup2(z, 1); dup2(z, 2); if (z > 2) close(z); }
    const char *home = getenv("HOME"); if (chdir(home ? home : "/")) {}
    if (!a->native && access("/usr/bin/tkx", X_OK) == 0) execl("/usr/bin/tkx", "tkx", a->exec, (char *)NULL);
    execl("/bin/sh", "sh", "-c", a->exec, (char *)NULL);
    _exit(127);
}
int main(void) {
    signal(SIGCHLD, SIG_IGN);
    rescan(); publish();
    int idle = 0;
    for (;;) {
        long s = syscall(1013);
        if (s == 1000) kill(1, SIGUSR1);        /* shut down: tkinit plays the shutdown sound, stops services and powers off */
        else if (s == 1001) kill(1, SIGINT);    /* restart */
        else if (s >= 0 && s < napps) { launch(&apps[s]); }
        else { usleep(80000); if (++idle % 300 == 0) { rescan(); publish(); } } /* ~every 24 s pick up newly installed programs */
    }
}
