/* tkwifi - Wi-Fi manager:  tkwifi status | list | add SSID | forget SSID | scan | connect SSID
 * Saved networks live in /etc/tkwifi.conf (mode 0600, one "SSID<TAB>password" per line). The driver cannot use the radio yet
 * (docs/WIFI.md), so scan and connect say so instead of pretending. */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <termios.h>
#include <unistd.h>
#define CONF "/etc/tkwifi.conf"

/* rewrite the config without `ssid`, then append it again with `pass` (NULL = forget); returns 1 if it was there */
static int update(const char *ssid, const char *pass) {
    char line[256], keep[64][256]; int n = 0, found = 0;
    FILE *f = fopen(CONF, "r");
    while (f && n < 64 && fgets(line, sizeof line, f)) {
        size_t l = strcspn(line, "\t");
        if (l == strlen(ssid) && !strncmp(line, ssid, l)) { found = 1; continue; }
        strcpy(keep[n++], line);
    }
    if (f) fclose(f);
    int fd = open(CONF ".tmp", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || !(f = fdopen(fd, "w"))) { perror(CONF); exit(1); }
    for (int i = 0; i < n; i++) fputs(keep[i], f);
    if (pass) fprintf(f, "%s\t%s\n", ssid, pass);
    if (fclose(f) || rename(CONF ".tmp", CONF)) { perror(CONF); exit(1); }
    return found;
}
static void read_password(char *p, int n) {
    struct termios old, quiet; int tty = !tcgetattr(0, &old);
    if (tty) { quiet = old; quiet.c_lflag &= ~(tcflag_t)ECHO; tcsetattr(0, TCSANOW, &quiet); fputs("Password (empty = open network): ", stderr); }
    if (!fgets(p, n, stdin)) p[0] = 0;
    p[strcspn(p, "\r\n")] = 0;
    if (tty) { tcsetattr(0, TCSANOW, &old); fputc('\n', stderr); }
}
int main(int argc, char **argv) {
    const char *c = argc > 1 ? argv[1] : "status";
    char st[160] = "";
    long state = syscall(1050, st);
    if (!strcmp(c, "status")) {
        printf("Wi-Fi: %s\n", state < 0 ? "not supported by this kernel" : st);
        if (state > 0) puts("Scanning and connecting are not implemented yet; use Ethernet or USB tethering.");
        return 0;
    }
    if (!strcmp(c, "list")) {
        char line[256]; FILE *f = fopen(CONF, "r");
        while (f && fgets(line, sizeof line, f)) { line[strcspn(line, "\t\n")] = 0; puts(line); }
        if (f) fclose(f);
        return 0;
    }
    if (argc > 2 && !strcmp(c, "add")) {
        const char *s = argv[2];
        if (!*s || strlen(s) > 32 || strpbrk(s, "\t\n")) { fprintf(stderr, "tkwifi: the SSID must be 1-32 characters\n"); return 1; }
        char p[80]; read_password(p, sizeof p);
        if (*p && (strlen(p) < 8 || strlen(p) > 63)) { fprintf(stderr, "tkwifi: a WPA password has 8-63 characters\n"); return 1; }
        update(s, p); printf("saved %s\n", s); return 0;
    }
    if (argc > 2 && !strcmp(c, "forget")) {
        if (!update(argv[2], NULL)) { fprintf(stderr, "tkwifi: '%s' is not saved\n", argv[2]); return 1; }
        return 0;
    }
    if (!strcmp(c, "scan") || !strcmp(c, "connect")) { fprintf(stderr, "tkwifi: %s is not implemented yet: the driver cannot use the radio (docs/WIFI.md)\n", c); return 1; }
    fprintf(stderr, "usage: tkwifi status | list | add SSID | forget SSID | scan | connect SSID\n");
    return 2;
}
