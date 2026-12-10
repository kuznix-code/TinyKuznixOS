/* tkfetch - fastfetch-like system information for TinyKuznixOS (works on any Linux with /proc) */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <unistd.h>

static const char *logo[] = {
"  _____ _             ",
" |_   _(_)_ __  _   _ ",
"   | | | | '_ \\| | | |",
"   | | | | | | | |_| |",
"   |_| |_|_| |_|\\__, |",
"  _  __          |___/ ",
" | |/ /_   _ ___ _ __  (_)_  __",
" | ' /| | | |_  / '_ \\| \\ \\/ /",
" | . \\| |_| |/ /| | | | |>  < ",
" |_|\\_\\\\__,_/___|_| |_|_/_/\\_\\",
};
static char *slurp(const char *p) { static char b[8][4096]; static int k; char *o = b[k++ & 7]; FILE *f = fopen(p, "r"); if (!f) return NULL; size_t n = fread(o, 1, 4095, f); fclose(f); o[n] = 0; return o; }
static int kv(const char *txt, const char *key, char *out, int max) {
    if (!txt) return 0;
    size_t kl = strlen(key);
    for (const char *l = txt; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL)
        if (!strncmp(l, key, kl)) {
            const char *v = l + kl;
            while (*v == ' ' || *v == '\t' || *v == ':' || *v == '=') v++;
            int i = 0;
            while (*v && *v != '\n' && i < max - 1) out[i++] = *v++;
            out[i] = 0;
            if (out[0] == '"') { memmove(out, out + 1, strlen(out)); char *q = strchr(out, '"'); if (q) *q = 0; }
            return 1;
        }
    return 0;
}
static void human(char *o, size_t n, long kb) { if (kb >= 1048576) snprintf(o, n, "%.2f GiB", kb / 1048576.0); else snprintf(o, n, "%.1f MiB", kb / 1024.0); }

int main(int argc, char **argv) {
    int color = isatty(1) && !(argc > 1 && !strcmp(argv[1], "--no-color"));
    const char *A = color ? "\033[1;36m" : "", *B = color ? "\033[1;32m" : "", *Z = color ? "\033[0m" : "";
    struct utsname u; uname(&u);
    char info[16][160]; int n = 0;
    char v[160], t[160];
    const char *user = getenv("USER"); if (!user) user = getuid() ? "user" : "root";
    snprintf(info[n++], 160, "%s%s%s@%s%s%s", B, user, Z, B, u.nodename, Z);
    { int l = (int)(strlen(user) + strlen(u.nodename) + 1); char *d = info[n++]; for (int i = 0; i < l; i++) d[i] = '-'; d[l] = 0; }
    char *osr = slurp("/etc/os-release");
    if (!kv(osr, "PRETTY_NAME", v, sizeof v)) strcpy(v, u.sysname);
    snprintf(info[n++], 160, "%sOS%s: %s %s", A, Z, v, u.machine);
    snprintf(info[n++], 160, "%sKernel%s: %s %s", A, Z, u.sysname, u.release);
    char *up = slurp("/proc/uptime");
    if (up) { long s = (long)atof(up); snprintf(info[n++], 160, "%sUptime%s: %ldd %ldh %ldm %lds", A, Z, s / 86400, s / 3600 % 24, s / 60 % 60, s % 60); }
    char *ini = slurp("/proc/1/comm");
    if (ini) { ini[strcspn(ini, "\n")] = 0; snprintf(info[n++], 160, "%sInit%s: %s", A, Z, ini); }
    const char *sh = getenv("SHELL");
    if (!sh) { char *c = slurp("/proc/self/status"); char pp[64]; if (kv(c, "PPid", pp, sizeof pp)) { char path[64]; snprintf(path, sizeof path, "/proc/%s/comm", pp); char *s = slurp(path); if (s) { s[strcspn(s, "\n")] = 0; sh = s; } } }
    if (sh) snprintf(info[n++], 160, "%sShell%s: %s", A, Z, sh);
    uint32_t fb[2] = {0, 0};
    if (syscall(1000, fb) == 0 && fb[0]) snprintf(info[n++], 160, "%sResolution%s: %ux%u", A, Z, fb[0], fb[1]);
    const char *term = getenv("TERM"); snprintf(info[n++], 160, "%sTerminal%s: %s", A, Z, term ? term : "tty/console");
    struct { unsigned char mac[6], up, pad; unsigned ip, mask, gw, dns; char name[8]; unsigned long long c[4]; } ni;
    if (syscall(1006, &ni) == 0 && ni.up) { unsigned char *b = (unsigned char *)&ni.ip; snprintf(info[n++], 160, "%sLocal IP%s: %d.%d.%d.%d (%s)", A, Z, b[0], b[1], b[2], b[3], ni.name); }
    char *ci = slurp("/proc/cpuinfo");
    if (kv(ci, "model name", v, sizeof v)) {
        int cores = 0; for (char *p = ci; (p = strstr(p, "processor")); p += 9) cores++;
        snprintf(info[n++], 160, "%sCPU%s: %s (%d)", A, Z, v, cores ? cores : 1);
    }
    char *mi = slurp("/proc/meminfo");
    if (mi && kv(mi, "MemTotal", v, sizeof v)) {
        long tot = atol(v), fr = kv(mi, "MemAvailable", t, sizeof t) ? atol(t) : (kv(mi, "MemFree", t, sizeof t) ? atol(t) : 0);
        char a[32], b[32]; human(a, sizeof a, tot - fr); human(b, sizeof b, tot);
        snprintf(info[n++], 160, "%sMemory%s: %s / %s (%ld%%)", A, Z, a, b, tot ? (tot - fr) * 100 / tot : 0);
    }
    char pal[200] = ""; if (color) { for (int i = 0; i < 8; i++) snprintf(pal + strlen(pal), 20, "\033[4%dm  ", i); strcat(pal, "\033[0m"); }
    int rows = n + (color ? 2 : 0), nl = (int)(sizeof logo / sizeof *logo);
    for (int i = 0; i < rows || i < nl; i++) {
        printf("%s%-31s%s", A, i < nl ? logo[i] : "", Z);
        if (i < n) printf("%s", info[i]);
        else if (color && i == n + 1) printf("%s", pal);
        putchar('\n');
    }
    return 0;
}
