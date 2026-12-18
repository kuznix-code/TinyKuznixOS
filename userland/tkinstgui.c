/* tkinstgui - graphical TinyKuznixOS installer (desktop). Pick a disk, choose "erase the disk" or "install alongside", confirm,
 * and it runs `tkinstall --yes ...` showing its output live. The text installer (tkinstall) does the real work. */
#include <fcntl.h>
#include <signal.h>
#include <sys/reboot.h>
#include <sys/wait.h>
#include <poll.h>
#include "tkgui.h"

struct disk { char name[32]; unsigned long long bytes; };
static struct disk disks[16]; static int nd;
static gwin g;
static int sel = -1, alongside, state; /* 0 choose, 1 confirm, 2 running, 3 done, 4 failed */
static int hover = -1;
static char logb[6000]; static int logn;
static int pipe_fd = -1; static pid_t child_pid;

static int is_whole(const char *n) { /* sda, vda, nvme0n1, mmcblk0 (not partitions) */
    size_t l = strlen(n);
    if (!strncmp(n, "nvme", 4) || !strncmp(n, "mmcblk", 6)) return !strstr(n, "p") || (strstr(n, "p") < n + 5);
    return l > 0 && !(n[l - 1] >= '0' && n[l - 1] <= '9');
}
static void list_disks(void) {
    FILE *f = fopen("/proc/partitions", "r"); char line[256];
    while (f && fgets(line, sizeof line, f) && nd < 16) {
        unsigned maj, min; unsigned long long blocks; char nm[32];
        if (sscanf(line, "%u %u %llu %31s", &maj, &min, &blocks, nm) != 4) continue;
        if (!strcmp(nm, "initrd") || !is_whole(nm)) continue;
        snprintf(disks[nd].name, sizeof disks[nd].name, "%s", nm); disks[nd].bytes = blocks * 1024; nd++;
    }
    if (f) fclose(f);
}
static void draw(void) {
    gw_rect(&g, 0, 0, g.w, g.h, C_BG);
    gw_rect(&g, 0, 0, g.w, 54, C_SIDE);
    gw_text(&g, 20, 8, "Install TinyKuznixOS", 0xffffff);
    gw_text(&g, 20, 28, state == 2 ? "Installing, please wait..." : state == 3 ? "Done" : "Choose the disk to install to", 0xcfe0f4);
    if (state == 0 || state == 1) {
        for (int i = 0; i < nd; i++) {
            int y = 70 + i * 44;
            gw_rect(&g, 20, y, g.w - 40, 40, i == sel ? 0xcfe3f7 : hover == i ? C_BTN_HI : 0xffffff);
            gw_rect(&g, 20, y, 4, 40, i == sel ? C_ACC : 0xd0d6dd);
            char b[96]; snprintf(b, sizeof b, "/dev/%s", disks[i].name); gw_text(&g, 36, y + 6, b, C_TXT);
            snprintf(b, sizeof b, "%.1f GB", disks[i].bytes / 1e9); gw_text(&g, 36, y + 22, b, C_DIM);
        }
        if (!nd) gw_text(&g, 24, 80, "No disks found.", C_BAD);
        int oy = g.h - 150;
        gw_rect(&g, 20, oy, 16, 16, 0xb0b8c2); gw_rect(&g, 22, oy + 2, 12, 12, alongside ? C_ACC : 0xffffff);
        gw_text(&g, 46, oy, "Install alongside existing systems (keep other partitions)", C_TXT);
        gw_text(&g, 46, oy + 18, alongside ? "Uses free space (UEFI multi-boot)." : "Erases the whole disk; / uses all of it.", C_DIM);
        if (state == 0) gw_button(&g, 20, g.h - 80, 200, 40, "Install", hover == 100 && sel >= 0, sel >= 0 ? 0xbfe0c8 : 0xe8e8e8);
        else {
            char b[120]; snprintf(b, sizeof b, "%s /dev/%s?", alongside ? "Install alongside on" : "ERASE and install on", disks[sel].name);
            gw_text(&g, 20, g.h - 100, b, C_BAD);
            gw_button(&g, 20, g.h - 80, 200, 40, "Yes, continue", hover == 101, 0xf0c4c0);
            gw_button(&g, 240, g.h - 80, 160, 40, "Cancel", hover == 102, C_BTN);
        }
    } else {
        gw_rect(&g, 20, 70, g.w - 40, g.h - 150, 0x101418);
        for (int j = 0; j < 1; j++) {}
        char tmp[6000]; snprintf(tmp, sizeof tmp, "%s", logb);
        int n = (g.h - 150) / 16 - 1;
        /* light text on the dark log box */
        char ln[120]; int cnt = 0; const char *e = tmp + strlen(tmp), *st = tmp;
        for (const char *q = e; q > tmp; q--) if (q[-1] == '\n' && ++cnt > n) { st = q; break; }
        int r = 0; for (const char *p = st; *p && r < n;) { int l = 0; while (*p && *p != '\n' && l < 110) { if (*p != '\r') ln[l++] = *p; p++; } if (*p == '\n') p++; ln[l] = 0; gw_text(&g, 28, 76 + r * 16, ln, 0xd8e4ee); r++; }
        if (state == 3) { gw_text(&g, 20, g.h - 70, "Installed. Remove the install media, then restart.", C_OK); gw_button(&g, 20, g.h - 46, 160, 34, "Restart", hover == 103, 0xbfe0c8); }
        if (state == 4) { gw_text(&g, 20, g.h - 70, "The installation failed (see the log above).", C_BAD); gw_button(&g, 20, g.h - 46, 160, 34, "Back", hover == 104, C_BTN); }
    }
    gw_present(&g);
}
static void start_install(void) {
    char *av[8]; int n = 0;
    av[n++] = "tkinstall"; av[n++] = "--yes"; av[n++] = "--disk"; av[n++] = disks[sel].name; av[n++] = alongside ? "--keep" : "--erase"; av[n] = NULL;
    pipe_fd = gw_run(av, &child_pid);
    if (pipe_fd < 0) { state = 4; return; }
    fcntl(pipe_fd, F_SETFL, O_NONBLOCK);
    logn = 0; logb[0] = 0; state = 2;
}
static void pump(void) {
    if (state != 2 || pipe_fd < 0) return;
    char b[512]; ssize_t n;
    while ((n = read(pipe_fd, b, sizeof b)) > 0) {
        if (logn + n >= (int)sizeof logb) { memmove(logb, logb + sizeof logb / 2, logn - sizeof logb / 2); logn -= sizeof logb / 2; }
        static int esc; /* strip ANSI colour sequences */
        for (ssize_t i = 0; i < n; i++) {
            unsigned char ch = (unsigned char)b[i];
            if (esc == 0 && ch == 0x1b) { esc = 1; continue; }
            if (esc == 1) { esc = (ch == '[') ? 2 : 0; continue; }
            if (esc == 2) { if (ch >= 0x40 && ch <= 0x7e) esc = 0; continue; }
            logb[logn++] = (char)ch;
        }
        logb[logn] = 0;
    }
    if (n == 0) { int st = 0; waitpid(child_pid, &st, 0); close(pipe_fd); pipe_fd = -1; state = (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 3 : 4; }
}
static int hit(int x, int y) {
    if (state == 0 || state == 1) {
        for (int i = 0; i < nd; i++) if (gw_in(x, y, 20, 70 + i * 44, g.w - 40, 40)) return i;
        if (gw_in(x, y, 20, g.h - 150, 400, 16)) return 200;
        if (state == 0 && gw_in(x, y, 20, g.h - 80, 200, 40)) return 100;
        if (state == 1 && gw_in(x, y, 20, g.h - 80, 200, 40)) return 101;
        if (state == 1 && gw_in(x, y, 240, g.h - 80, 160, 40)) return 102;
    }
    if (state == 3 && gw_in(x, y, 20, g.h - 46, 160, 34)) return 103;
    if (state == 4 && gw_in(x, y, 20, g.h - 46, 160, 34)) return 104;
    return -1;
}
int main(void) {
    if (gw_open(&g, 620, 440, "Installer")) { fprintf(stderr, "tkinstgui: needs the desktop (mode=desktop)\n"); return 1; }
    list_disks();
    draw();
    for (;; usleep(20000)) {
        struct gev e; int redraw = 0;
        while (gw_event(&g, &e)) {
            if (e.type == GEV_CLOSE) { if (state != 2) { gw_close(&g); return 0; } }
            if (e.type == GEV_MOUSE) {
                int h = hit(e.a, e.b);
                if (h != hover) { hover = h; redraw = 1; }
                if (e.c & 1) {
                    if (h >= 0 && h < 100 && state == 0) sel = h;
                    else if (h == 200 && state == 0) alongside = !alongside;
                    else if (h == 100 && sel >= 0) state = 1;
                    else if (h == 101) start_install();
                    else if (h == 102) state = 0;
                    else if (h == 103) { sync(); reboot(RB_AUTOBOOT); }
                    else if (h == 104) state = 0;
                    redraw = 1;
                }
            }
        }
        int before = logn; pump(); if (logn != before || state >= 3) redraw = 1;
        static int last_state = -1; if (state != last_state) { last_state = state; redraw = 1; }
        if (redraw) draw();
    }
}
