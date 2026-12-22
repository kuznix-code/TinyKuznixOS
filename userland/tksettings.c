/* tksettings - TinyKuznixOS desktop Settings: wallpaper (with preview of every wallpaper), themes, sound, network, updates, about. */
#include <dirent.h>
#include <signal.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#include "third_party/stb_image.h"
#include "tkgui.h"

#define WALLDIR "/usr/share/wallpapers"
#define TW 104
#define TH 58
#define PW 280
#define PH 158
#define MAXWALL 64
#define SIDE 140
static gwin g;
static int tab, mx_, my_, hover = -1, sel_wall = -1, page, keep_wall;
static char *walls[MAXWALL]; static int nwalls;
static uint32_t *thumb[MAXWALL], *preview; static int preview_for = -2;
static char cur_theme[24] = "win11", cur_wall[64] = "";
static char out[2048]; static int out_set;
static const char *tabs[] = {"Wallpaper", "Themes", "Sound", "Network", "Updates", "About"};
#include "themes_gen.h"
static const struct { const char *id, *name, *desc; } THEMES[] = {
    {"win11", "Windows 11", "centred start, light"}, {"win11dark", "Windows 11 dark", "centred start, dark"},
    {"win10", "Windows 10", "start button at the left"}, {"win7", "Windows 7", "Aero look, start orb"},
    {"winxp", "Windows XP", "green start button"}, {"bfdi", "BFDI", "colourful, never the default"},
    {"classic", "Classic dark", "the original look"}, {"tkos01", "TinyKuznixOS 0.1.x", "bar on top, version + uptime"},
#define X(id, n, wall, name, desc) {id, name, desc},
    GEN_THEMES(X)
#undef X
};
#define NTH (8 + NGEN_THEMES)
/* theme list: three columns */
#define TCOLS 3
#define TROWS ((NTH + TCOLS - 1) / TCOLS)
#define TCW 206
#define TX(i) (cx + (i) / TROWS * TCW)
#define TY(i) (48 + (i) % TROWS * 36)
#define KEEP_Y (48 + TROWS * 36 + 8)

static int cmp(const void *a, const void *b) { return strcmp(*(char **)a, *(char **)b); }
static uint32_t *load_scaled(const char *name, int tw, int th) {
    char path[300]; snprintf(path, sizeof path, WALLDIR "/%s.jpg", name);
    int w, h, ch;
    unsigned char *rgb = stbi_load(path, &w, &h, &ch, 3);
    if (!rgb) return NULL;
    uint32_t *o = malloc((size_t)tw * th * 4);
    if (!o) { stbi_image_free(rgb); return NULL; }
    for (int y = 0; y < th; y++) for (int x = 0; x < tw; x++) {
        int x0 = x * w / tw, x1 = (x + 1) * w / tw, y0 = y * h / th, y1 = (y + 1) * h / th; if (x1 <= x0) x1 = x0 + 1; if (y1 <= y0) y1 = y0 + 1;
        int r = 0, gg = 0, b = 0, c = 0;
        for (int j = y0; j < y1; j += 2) for (int i = x0; i < x1; i += 2) { const unsigned char *q = rgb + ((size_t)j * w + i) * 3; r += q[0]; gg += q[1]; b += q[2]; c++; }
        o[y * tw + x] = (uint32_t)((r / c) << 16 | (gg / c) << 8 | (b / c));
    }
    stbi_image_free(rgb);
    return o;
}
static void load_conf(void) {
    FILE *f = fopen("/etc/tkwall.conf", "r"); char l[160];
    while (f && fgets(l, sizeof l, f)) {
        l[strcspn(l, "\n")] = 0;
        if (!strncmp(l, "theme=", 6)) snprintf(cur_theme, sizeof cur_theme, "%s", l + 6);
        else if (!strncmp(l, "wallpaper=", 10)) snprintf(cur_wall, sizeof cur_wall, "%s", l + 10);
    }
    if (f) fclose(f);
}
static void load_walls(void) {
    DIR *d = opendir(WALLDIR); struct dirent *e;
    while (d && (e = readdir(d)) && nwalls < MAXWALL) {
        size_t l = strlen(e->d_name);
        if (l > 4 && !strcmp(e->d_name + l - 4, ".jpg")) walls[nwalls++] = strndup(e->d_name, l - 4);
    }
    if (d) closedir(d);
    qsort(walls, nwalls, sizeof *walls, cmp);
    for (int i = 0; i < nwalls; i++) { thumb[i] = load_scaled(walls[i], TW, TH); if (!strcmp(walls[i], cur_wall)) sel_wall = i; }
    if (sel_wall < 0 && nwalls) sel_wall = 0;
}
static void run_capture(char *const av[]) {
    gw_rect(&g, SIDE + 10, 60, g.w - SIDE - 20, 20, C_BG); gw_text(&g, SIDE + 12, 60, "Working...", C_DIM); gw_present(&g);
    pid_t pid; size_t n = 0;
    int fd = gw_run(av, &pid);
    if (fd >= 0) { ssize_t r; while (n < sizeof out - 1 && (r = read(fd, out + n, sizeof out - 1 - n)) > 0) n += (size_t)r; close(fd); waitpid(pid, NULL, 0); }
    out[n] = 0; out_set = 1;
    char *w = out; int esc = 0; /* drop ANSI colour codes */
    for (char *r = out; *r; r++) {
        unsigned char ch = (unsigned char)*r;
        if (!esc && ch == 0x1b) { esc = 1; continue; }
        if (esc == 1) { esc = ch == '[' ? 2 : 0; continue; }
        if (esc == 2) { if (ch >= 0x40 && ch <= 0x7e) esc = 0; continue; }
        *w++ = *r;
    }
    *w = 0;
}
static void text_block(int x, int y, const char *s, int maxlines, uint32_t col) {
    char line[160]; int n = 0, cols = (g.w - x - 16) / 8; if (cols > 150) cols = 150;
    while (*s && n < maxlines) {
        int l = 0; while (*s && *s != '\n' && l < cols) line[l++] = *s++; /* long lines wrap */
        if (*s == '\n') s++;
        line[l] = 0; gw_text(&g, x, y + n * 18, line, col); n++;
    }
}
static void draw(void) {
    gw_rect(&g, 0, 0, g.w, g.h, C_BG);
    gw_rect(&g, 0, 0, SIDE, g.h, C_SIDE);
    for (int i = 0; i < 6; i++) {
        if (i == tab) gw_rect(&g, 0, 10 + i * 36, SIDE, 32, C_SIDE_HI);
        else if (hover == 100 + i) gw_rect(&g, 0, 10 + i * 36, SIDE, 32, 0x354a60);
        gw_text(&g, 16, 18 + i * 36, tabs[i], 0xffffff);
    }
    int cx = SIDE + 16;
    gw_text(&g, cx, 14, tabs[tab], C_ACC);
    gw_rect(&g, cx, 34, g.w - cx - 16, 1, 0xc8ced6);
    if (tab == 0) {
        if (sel_wall >= 0 && preview_for != sel_wall) { free(preview); preview = load_scaled(walls[sel_wall], PW, PH); preview_for = sel_wall; }
        gw_rect(&g, cx, 50, PW + 2, PH + 2, 0x888888);
        if (preview) gw_img(&g, cx + 1, 51, PW, PH, preview); else gw_text(&g, cx + 40, 120, "Select a wallpaper", C_DIM);
        if (sel_wall >= 0) gw_text(&g, cx, 50 + PH + 10, walls[sel_wall], C_TXT);
        gw_text(&g, cx, 50 + PH + 30, "Current:", C_DIM); gw_text(&g, cx + 64, 50 + PH + 30, cur_wall[0] ? cur_wall : "(theme default)", C_TXT);
        gw_button(&g, cx, 50 + PH + 56, 130, 30, "Apply", hover == 1, C_BTN);
        gw_button(&g, cx + 140, 50 + PH + 56, 130, 30, "Next wallpaper", hover == 2, C_BTN);
        int gx = cx + PW + 20, per = 12, npg = (nwalls + per - 1) / per;
        for (int k = 0; k < per; k++) {
            int i = page * per + k; if (i >= nwalls) break;
            int x = gx + (k % 3) * (TW + 8), y = 50 + (k / 3) * (TH + 24);
            gw_rect(&g, x - 2, y - 2, TW + 4, TH + 4, i == sel_wall ? C_ACC : (hover == 300 + i ? 0x9aa5b1 : 0xd8dde3));
            if (thumb[i]) gw_img(&g, x, y, TW, TH, thumb[i]);
            gw_text(&g, x, y + TH + 4, walls[i], C_DIM);
        }
        if (npg > 1) { char b[24]; snprintf(b, sizeof b, "%d/%d", page + 1, npg); gw_button(&g, gx, g.h - 44, 30, 26, "<", hover == 3, C_BTN); gw_text(&g, gx + 46, g.h - 40, b, C_TXT); gw_button(&g, gx + 100, g.h - 44, 30, 26, ">", hover == 4, C_BTN); }
    } else if (tab == 1) {
        for (int i = 0; i < NTH; i++) {
            int x = TX(i), y = TY(i), on = !strcmp(cur_theme, THEMES[i].id);
            gw_rect(&g, x, y, TCW - 6, 32, hover == 200 + i ? C_BTN_HI : 0xffffff);
            gw_rect(&g, x + 6, y + 8, 16, 16, on ? C_ACC : 0xb0b8c2); if (!on) gw_rect(&g, x + 8, y + 10, 12, 12, 0xffffff);
            gw_text(&g, x + 30, y + 8, THEMES[i].name, C_TXT);
        }
        gw_rect(&g, cx, KEEP_Y, 16, 16, 0xb0b8c2); gw_rect(&g, cx + 2, KEEP_Y + 2, 12, 12, keep_wall ? C_ACC : 0xffffff);
        gw_text(&g, cx + 26, KEEP_Y, "Keep my wallpaper when switching theme", C_TXT);
        if (hover >= 200 && hover < 200 + NTH) gw_text(&g, cx, KEEP_Y + 26, THEMES[hover - 200].desc, C_DIM);
    } else if (tab == 2) {
        long hda = syscall(1017);
        gw_text(&g, cx, 50, hda > 0 ? "HD-Audio output: detected" : "HD-Audio output: not detected", hda > 0 ? C_OK : C_BAD);
        gw_button(&g, cx, 90, 190, 32, "Play startup sound", hover == 10, C_BTN);
        gw_button(&g, cx, 132, 190, 32, "Play shutdown sound", hover == 11, C_BTN);
        gw_text(&g, cx, 190, "Mute at boot: set sound=0 in /etc/tkinit.conf", C_DIM);
    } else if (tab == 3) {
        gw_button(&g, cx, 48, 150, 28, "Refresh", hover == 20, C_BTN);
        gw_button(&g, cx + 320, 48, 150, 28, "Wi-Fi status", hover == 22, C_BTN);
        gw_button(&g, cx + 160, 48, 150, 28, "Renew DHCP", hover == 21, C_BTN);
        if (out_set) text_block(cx, 92, out, 16, C_TXT); else gw_text(&g, cx, 92, "Press Refresh to show the network interfaces.", C_DIM);
    } else if (tab == 4) {
        gw_button(&g, cx, 48, 190, 28, "Check for updates", hover == 30, C_BTN);
        if (out_set) text_block(cx, 92, out, 16, C_TXT);
        else gw_text(&g, cx, 92, "Source: url= in /etc/tkupdate.conf (http).", C_DIM);
        gw_button(&g, cx, g.h - 48, 190, 30, "Install update", hover == 31, C_BTN);
    } else {
        struct utsname u; uname(&u);
        gw_text(&g, cx, 50, "TinyKuznixOS", C_ACC);
        char b[160]; snprintf(b, sizeof b, "Version  %s", u.release); gw_text(&g, cx, 80, b, C_TXT);
        snprintf(b, sizeof b, "Machine  %s", u.machine); gw_text(&g, cx, 100, b, C_TXT);
        snprintf(b, sizeof b, "Theme    %s", cur_theme); gw_text(&g, cx, 120, b, C_TXT);
        gw_text(&g, cx, 160, "A small non-Linux kernel that runs Linux/musl programs.", C_DIM);
    }
    gw_present(&g);
}
static int hit(int x, int y) {
    int cx = SIDE + 16;
    if (x < SIDE) { int i = (y - 10) / 36; return y >= 10 && i < 6 ? 100 + i : -1; }
    if (tab == 0) {
        if (gw_in(x, y, cx, 50 + PH + 56, 130, 30)) return 1;
        if (gw_in(x, y, cx + 140, 50 + PH + 56, 130, 30)) return 2;
        int gx = cx + PW + 20;
        for (int k = 0; k < 12; k++) { int i = page * 12 + k; if (i >= nwalls) break; if (gw_in(x, y, gx + (k % 3) * (TW + 8) - 2, 48 + (k / 3) * (TH + 24), TW + 4, TH + 4)) return 300 + i; }
        if (gw_in(x, y, gx, g.h - 44, 30, 26)) return 3;
        if (gw_in(x, y, gx + 100, g.h - 44, 30, 26)) return 4;
    } else if (tab == 1) {
        for (int i = 0; i < NTH; i++) if (gw_in(x, y, TX(i), TY(i), TCW - 6, 32)) return 200 + i;
        if (gw_in(x, y, cx, KEEP_Y, 400, 16)) return 5;
    } else if (tab == 2) {
        if (gw_in(x, y, cx, 90, 190, 32)) return 10;
        if (gw_in(x, y, cx, 132, 190, 32)) return 11;
    } else if (tab == 3) {
        if (gw_in(x, y, cx, 48, 150, 28)) return 20;
        if (gw_in(x, y, cx + 160, 48, 150, 28)) return 21;
        if (gw_in(x, y, cx + 320, 48, 150, 28)) return 22;
    } else if (tab == 4) {
        if (gw_in(x, y, cx, 48, 190, 28)) return 30;
        if (gw_in(x, y, cx, g.h - 48, 190, 30)) return 31;
    }
    return -1;
}
static void act(int h) {
    char cmd[200];
    if (h >= 100 && h < 106) { tab = h - 100; out_set = 0; if (tab == 3) run_capture((char *[]){"tkbox", "ifconfig", NULL}); }
    else if (h >= 300) { sel_wall = h - 300; }
    else if (h == 1 && sel_wall >= 0) { snprintf(cmd, sizeof cmd, "tkwall set %s", walls[sel_wall]); gw_spawn(cmd); snprintf(cur_wall, sizeof cur_wall, "%s", walls[sel_wall]); }
    else if (h == 2) { gw_spawn("tkwall next"); }
    else if (h == 3 && page > 0) page--;
    else if (h == 4 && (page + 1) * 12 < nwalls) page++;
    else if (h == 5) keep_wall = !keep_wall;
    else if (h >= 200 && h < 200 + NTH) {
        snprintf(cmd, sizeof cmd, "tkwall theme %s%s", THEMES[h - 200].id, keep_wall ? " keep" : "");
        gw_spawn(cmd); snprintf(cur_theme, sizeof cur_theme, "%s", THEMES[h - 200].id);
    }
    else if (h == 10) gw_spawn("tkplay /usr/share/sounds/startup.wav");
    else if (h == 11) gw_spawn("tkplay /usr/share/sounds/shutdown.wav");
    else if (h == 20) run_capture((char *[]){"tkbox", "ifconfig", NULL});
    else if (h == 21) run_capture((char *[]){"tkbox", "dhcp", NULL});
    else if (h == 22) run_capture((char *[]){"tkwifi", "status", NULL});
    else if (h == 30) run_capture((char *[]){"tkupdate", "--check", NULL});
    else if (h == 31) gw_spawn("tkupdate --yes > /tmp/tkupdate.log 2>&1");
}
int main(void) {
    signal(SIGCHLD, SIG_IGN);
    if (gw_open(&g, 800, 470, "Settings")) { fprintf(stderr, "tksettings: needs the desktop (mode=desktop)\n"); return 1; }
    load_conf(); load_walls();
    draw();
    for (int idle = 0;; usleep(8000)) {
        struct gev e; int redraw = 0;
        while (gw_event(&g, &e)) {
            idle = 0;
            if (e.type == GEV_CLOSE) { gw_close(&g); return 0; }
            if (e.type == GEV_MOUSE) {
                mx_ = e.a; my_ = e.b;
                int h = hit(mx_, my_);
                if (h != hover) { hover = h; redraw = 1; }
                if (e.c & 1) { act(h); redraw = 1; }
            }
            if (e.type == GEV_KEY && e.a == 'q') { gw_close(&g); return 0; }
        }
        if (redraw) draw();
        if (++idle > 100000) idle = 0;
    }
}
