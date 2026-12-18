/* tklauncher - full-screen launcher for the device profiles (tv, phone, pda, tablet, oldphone).
 * Profile: argv[1] or "profile=" in /etc/tk.conf. Mouse/touch and keyboard (arrows, Enter, digits, Backspace). */
#include "tkgui.h"
#include <time.h>
#include <sys/wait.h>

enum { P_TV, P_PHONE, P_PDA, P_TABLET, P_OLD };
static const char *PNAME[] = {"tv", "phone", "pda", "tablet", "oldphone"};
struct item { const char *label, *cmd; uint32_t col; };
static const struct item ITEMS[] = {
    {"Terminal", NULL, 0x34495e}, {"Settings", "/usr/bin/tksettings", 0x0067c0}, {"Network", "/usr/bin/tksettings", 0x16a085},
    {"Install", "/usr/bin/tkinstgui", 0x8e44ad}, {"Restart", "/bin/tkbox reboot", 0xd35400}, {"Power off", "/bin/tkbox poweroff", 0xc0392b},
};
#define NIT 6
static int prof, sel, W, H, SC;

static void ts(gwin *g, int x, int y, const char *s, uint32_t fg, int sc) { /* scaled text */
    for (; *s; s++, x += 8 * sc) {
        unsigned char ch = (unsigned char)*s; if (ch < 32 || ch > 126) continue;
        const unsigned char *gl = &font8x16[(ch - 32) * 16];
        for (int j = 0; j < 16; j++) for (int i = 0; i < 8; i++) if (gl[j] & (0x80 >> i)) gw_rect(g, x + i * sc, y + j * sc, sc, sc, fg);
    }
}
static int tw(const char *s, int sc) { return (int)strlen(s) * 8 * sc; }
static int pw(void) { return prof == P_PHONE ? (H * 9 / 16 < W ? H * 9 / 16 : W) : W; }   /* phone: portrait column, centred */
static int px0(void) { return (W - pw()) / 2; }

static void rect_of(int i, int *x, int *y, int *w, int *h) { /* tile / row rectangle of item i */
    int cw = pw(), ox = px0();
    switch (prof) {
    case P_TV: { int tw_ = (W - W / 12) / 6; *w = tw_ - 24; *h = H / 3; *x = W / 24 + i * tw_ + 12; *y = H / 2 - *h / 2; break; }
    case P_PHONE: { int c = 3, g = cw / 24; *w = (cw - g * (c + 1)) / c; *h = *w; *x = ox + g + (i % c) * (*w + g); *y = 8 * SC * 2 + 40 + g + (i / c) * (*h + g); break; }
    case P_TABLET: { int c = 3, g = W / 30; *w = (W - g * (c + 1)) / c; *h = (H - 120 - g * 3) / 2; *x = g + (i % c) * (*w + g); *y = 70 + g + (i / c) * (*h + g); break; }
    case P_PDA: *x = 0; *w = W; *h = 22 * SC; *y = 20 * SC + i * *h; break;
    default: *x = 0; *w = W; *h = 12 * SC + 4; *y = 14 * SC + i * *h; break;
    }
}
static void clock_str(char *b, size_t n) { time_t t = time(NULL); int tz = 0; FILE *f = fopen("/etc/tk.conf", "r"); char l[128];
    while (f && fgets(l, sizeof l, f)) if (!strncmp(l, "tz=", 3)) tz = atoi(l + 3); if (f) fclose(f);
    t += tz * 60; struct tm *m = gmtime(&t); snprintf(b, n, "%02d:%02d", m->tm_hour, m->tm_min); }

static void draw(gwin *g) {
    char clk[16]; clock_str(clk, sizeof clk);
    int x, y, w, h;
    if (prof == P_OLD) { /* monochrome green LCD, T9 style: numbered menu, soft keys */
        uint32_t bg = 0x9bb03a, fg = 0x1d2a10; gw_rect(g, 0, 0, W, H, bg);
        ts(g, 4, 2, "TinyKuznixOS", fg, SC); ts(g, W - tw(clk, SC) - 4, 2, clk, fg, SC); gw_rect(g, 0, 12 * SC, W, 2, fg);
        for (int i = 0; i < NIT; i++) { rect_of(i, &x, &y, &w, &h); char b[40]; snprintf(b, sizeof b, "%d %s", i + 1, ITEMS[i].label);
            if (i == sel) gw_rect(g, x, y, w, h, fg);
            ts(g, 8, y + 2, b, i == sel ? bg : fg, SC); }
        gw_rect(g, 0, H - 14 * SC, W, 2, fg); ts(g, 6, H - 12 * SC, "Select", fg, SC); ts(g, W - tw("Back", SC) - 6, H - 12 * SC, "Back", fg, SC);
        return;
    }
    if (prof == P_PDA) {
        gw_rect(g, 0, 0, W, H, 0xffffff); gw_rect(g, 0, 0, W, 18 * SC, 0x0a246a);
        ts(g, 6, 2 * SC, "Start", 0xffffff, SC); ts(g, W - tw(clk, SC) - 6, 2 * SC, clk, 0xffffff, SC);
        for (int i = 0; i < NIT; i++) { rect_of(i, &x, &y, &w, &h); if (i == sel) gw_rect(g, x, y, w, h, 0x0a246a);
            gw_rect(g, 6, y + 4, h - 8, h - 8, ITEMS[i].col); ts(g, h + 6, y + (h - 16 * SC) / 2, ITEMS[i].label, i == sel ? 0xffffff : 0, SC); }
        gw_rect(g, 0, H - 20 * SC, W, 20 * SC, 0xd4d0c8); ts(g, 6, H - 18 * SC, "Today   Calendar   Contacts", 0, SC);
        return;
    }
    gw_rect(g, 0, 0, W, H, prof == P_TV ? 0x0b1020 : prof == P_PHONE ? 0x000000 : 0x1c2833);
    int cw = pw(), ox = px0();
    if (prof == P_PHONE) gw_rect(g, ox, 0, cw, H, 0x16202b);
    if (prof == P_TV) { ts(g, W / 12, H / 12, "TinyKuznixOS TV", 0xffffff, SC * 2); ts(g, W - W / 12 - tw(clk, SC * 2), H / 12, clk, 0xaab4c4, SC * 2); }
    else { ts(g, ox + 12, 8, clk, 0xffffff, SC); ts(g, ox + cw - tw("TinyKuznixOS", 1) - 12, 14, "TinyKuznixOS", 0xaab4c4, 1); }
    if (prof == P_TABLET) ts(g, 24, 24 + 4, "Tablet", 0xffffff, SC * 2);
    for (int i = 0; i < NIT; i++) { rect_of(i, &x, &y, &w, &h);
        gw_rect(g, x, y, w, h, ITEMS[i].col); if (i == sel) { gw_rect(g, x - 4, y - 4, w + 8, 4, 0xffffff); gw_rect(g, x - 4, y + h, w + 8, 4, 0xffffff); gw_rect(g, x - 4, y, 4, h, 0xffffff); gw_rect(g, x + w, y, 4, h, 0xffffff); }
        int s2 = prof == P_TV ? SC * 2 : SC; ts(g, x + (w - tw(ITEMS[i].label, s2)) / 2, y + h / 2 - 8 * s2, ITEMS[i].label, 0xffffff, s2); }
    if (prof == P_PHONE) { int by = H - 48; gw_rect(g, ox, by, cw, 48, 0x0d141b);            /* navigation bar: back, home, recents */
        for (int k = 0; k < 3; k++) { int cx = ox + cw * (2 * k + 1) / 6; if (k == 0) ts(g, cx - 8, by + 14, "<", 0xffffff, 2); else if (k == 1) ts(g, cx - 8, by + 14, "o", 0xffffff, 2); else ts(g, cx - 8, by + 14, "#", 0xffffff, 2); } }
    if (prof == P_TABLET) { gw_rect(g, W / 4, H - 70, W / 2, 56, 0x2c3e50); for (int k = 0; k < 5; k++) gw_rect(g, W / 4 + 24 + k * (W / 2 - 48) / 5, H - 60, 36, 36, ITEMS[k].col); }
}
static void run(int i) {
    if (i < 0 || i >= NIT) return;
    if (!ITEMS[i].cmd) { _exit(0); }            /* Terminal: leave the launcher, the console window is underneath */
    gw_spawn(ITEMS[i].cmd);
}
int main(int argc, char **argv) {
    char pn[32] = "";
    if (argc > 1) snprintf(pn, sizeof pn, "%s", argv[1]);
    else { FILE *f = fopen("/etc/tk.conf", "r"); char l[128]; while (f && fgets(l, sizeof l, f)) if (!strncmp(l, "profile=", 8)) { snprintf(pn, sizeof pn, "%s", l + 8); pn[strcspn(pn, "\r\n")] = 0; } if (f) fclose(f); }
    for (int i = 0; i < 5; i++) if (!strcmp(pn, PNAME[i])) prof = i;
    gwin g = {0}; signal(SIGCHLD, SIG_IGN);
    long id = syscall(1030, 0L, 0L, "launcher", 1L);          /* flag 1 = fullscreen, borderless */
    if (id < 0) { fprintf(stderr, "tklauncher: needs desktop mode\n"); return 1; }
    { long sz = syscall(1034, id); g.id = (int)id; g.w = (int)(sz >> 16); g.h = (int)(sz & 0xFFFF); g.px = malloc((size_t)g.w * g.h * 4); }
    W = g.w; H = g.h; SC = H >= 700 ? 2 : 1; if (prof == P_OLD || prof == P_PDA) SC = H >= 600 ? 2 : 1; if (prof == P_OLD && H >= 900) SC = 3;
    int dirty = 1, esc = 0; time_t last = 0;
    for (;;) {
        struct gev e;
        while (gw_event(&g, &e)) {
            dirty = 1;
            if (e.type == GEV_CLOSE) return 0;
            if (e.type == GEV_MOUSE && e.c) { for (int i = 0; i < NIT; i++) { int x, y, w, h; rect_of(i, &x, &y, &w, &h); if (gw_in(e.a, e.b, x, y, w, h)) { sel = i; draw(&g); gw_present(&g); run(i); } } }
            if (e.type == GEV_KEY) { int c = e.a;
                if (esc == 1) { esc = c == '[' ? 2 : 0; continue; }
                if (esc == 2) { esc = 0; int cols = prof == P_TV ? 6 : prof == P_PHONE || prof == P_TABLET ? 3 : 1;
                    if (c == 'C') sel = (sel + 1) % NIT; else if (c == 'D') sel = (sel + NIT - 1) % NIT;
                    else if (c == 'B') sel = (sel + (cols > 1 ? cols : 1)) % NIT; else if (c == 'A') sel = (sel + NIT - (cols > 1 ? cols : 1)) % NIT; continue; }
                if (c == 27) esc = 1; else if (c == '\r' || c == '\n') run(sel);
                else if (c >= '1' && c <= '0' + NIT) { sel = c - '1'; if (prof == P_OLD) run(sel); } }
        }
        time_t now = time(NULL); if (now != last) { last = now; dirty = 1; }   /* repaint every second: other windows/terminal output may have drawn over us */
        if (dirty) { draw(&g); gw_present(&g); dirty = 0; }
        usleep(30000);
    }
}
