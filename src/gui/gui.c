/* TinyKuznixOS - framebuffer console; with TK_DESKTOP=1 also a Windows 11 style desktop (taskbar, start menu with the installed
 * applications, draggable terminal window, mouse cursor). Server builds compile with TK_DESKTOP=0 and contain none of it.
 *
 * Rendering never reads the framebuffer (it is uncached/write-combined on real hardware, reads are 10-50x slower than writes):
 * terminal output only updates the character cells, and one flush() per write draws the cells that really changed. Moving the
 * window draws it at its new place and repaints only the strips of wallpaper it uncovered. */
#include "../tk.h"
#include "../core/font_data.h"

static u32 *fb;
static int W, H, S, swap;

static u32 cv(u32 c) { return swap ? ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF) : c; }

static void rect(int x, int y, int w, int h, u32 c) {
    if (x < 0) w += x, x = 0;
    if (y < 0) h += y, y = 0;
    if (x + w > W) w = W - x;
    if (y + h > H) h = H - y;
    if (w <= 0 || h <= 0) return;
    c = cv(c);
    for (int j = 0; j < h; j++) {
        u32 *p = fb + (u64)(y + j) * S + x;
        for (int i = 0; i < w; i++) p[i] = c;
    }
}

static void glyph(int x, int y, u8 ch, u32 fg, u32 bg) {
    if (ch < 32 || ch > 126) ch = ' ';
    const u8 *g = &font8x16[(ch - 32) * 16];
    fg = cv(fg); bg = cv(bg);
    for (int j = 0; j < 16; j++) {
        u32 *p = fb + (u64)(y + j) * S + x;
        u8 b = g[j];
        for (int i = 0; i < 8; i++) p[i] = (b & (0x80 >> i)) ? fg : bg;
    }
}

static void text(int x, int y, const char *s, u32 fg, u32 bg) {
    for (; *s; s++, x += 8) glyph(x, y, (u8)*s, fg, bg);
}

static const u32 pal[16] = {0x101418, 0xcc3b3b, 0x3bb36b, 0xd0a93b, 0x3b78cc, 0xb04fc8, 0x3bb8c8, 0xd0d4d8,
                            0x5a6068, 0xff6b6b, 0x6bf0a0, 0xffd866, 0x6ba8ff, 0xe08aff, 0x6be8ff, 0xffffff};

/* ---- terminal state ---- */
static int cols, rows, cx, cy, ox, oy; /* content origin in pixels */
static u16 *cells, *shown;             /* shown[] = what is on the screen, flush() draws the difference */
static u64 cells_cap;                  /* capacity of `cells` (and of `shown`) in entries */
static int dlo, dhi = -1;              /* dirty row range */
#if TK_DESKTOP
static int gui_want;                   /* mode=desktop requested: the desktop comes up after boot (gui_start) */
#endif
/* escape-sequence parser + attributes */
static int fgc = 7, bgc = 0, bold, rev, caret_on, cursor_vis = 1;
static int esc_state, esc_np, esc_priv, esc_inter, esc_p[16], esc_str;
static int rtop, rbot;                 /* scroll region (inclusive rows) */
static int svx, svy, g0_gfx, utf_left, utf_cp;

#if TK_DESKTOP
static int gui_on, gui_hold, win_vis = 1, menu_open;
#define TB_H 40      /* taskbar */
#define TITLE_H 30   /* window title bar */
#define MENU_MAX 64
/* themes: 0 = Windows 11 (light, default), 1 = BFDI (never the default), 2 = classic dark, 3 = Windows 11 dark,
 * 4 = Windows 10, 5 = Windows 7, 6 = Windows XP, 7 = TinyKuznixOS 0.1.x.
 * layout: 0 = centred start button, bar at the bottom (Windows 11, other themes) / 1 = start button at the left (Windows 10/7/XP) /
 *         2 = bar at the TOP with the version at the left and uptime + RAM at the right (0.1.x).  style: 0 logo, 1 Win7 orb, 2 XP "start" button. */
struct theme { u32 desk, bar, bar_txt, bar_dim, title, title_txt, frame, menu, menu_txt, menu_hi, accent; u8 layout, style; };
static const struct theme themes[] = {
    {0x2b6cb0, 0xe9edf3, 0x1b1b1b, 0x585858, 0xf3f3f3, 0x1b1b1b, 0xbfc5cc, 0xf6f8fb, 0x1b1b1b, 0xdce7f5, 0x0067c0, 0, 0},
    {0x4fc3f7, 0x1565c0, 0xffffff, 0xcfe8ff, 0xfb8c00, 0xffffff, 0x0a141c, 0xfff3e0, 0x202020, 0xffcc80, 0xfb8c00, 0, 0},
    {0x1d3b53, 0x0f1d29, 0xffffff, 0xa8c8e0, 0x2e6f9e, 0xffffff, 0x0a141c, 0x16283a, 0xe8f0f6, 0x2e6f9e, 0x2e6f9e, 0, 0},
    {0x0b2a4a, 0x1c1c1c, 0xffffff, 0xa0a0a0, 0x202020, 0xffffff, 0x3a3a3a, 0x2b2b2b, 0xffffff, 0x3d3d3d, 0x60cdff, 0, 0},
    {0x0a3d6b, 0x101010, 0xffffff, 0xb0b0b0, 0xffffff, 0x000000, 0x6a6a6a, 0x1f1f1f, 0xffffff, 0x3a3a3a, 0x0078d7, 1, 0},
    {0x2f6ea5, 0x3a6ea5, 0xffffff, 0xd0e0f4, 0xbcd4ee, 0x000000, 0x2a4d7a, 0xd9e6f5, 0x1b1b1b, 0x9fc3e8, 0x3a9ad9, 1, 1},
    {0x3a6ea5, 0x245edb, 0xffffff, 0xcfe0ff, 0x0a58d8, 0xffffff, 0x0831d9, 0xffffff, 0x000000, 0x316ac5, 0x3c9a3c, 1, 2},
    {0x14202c, 0x202830, 0xffffff, 0xa8c8e0, 0x2e6f9e, 0xffffff, 0x0a141c, 0x16283a, 0xe8f0f6, 0x2e6f9e, 0x4fc3f7, 2, 0},
#include "themes_gen.h"
};
#define NTHEMES ((int)(sizeof themes / sizeof *themes))
static int theme;
#define TH (themes[theme])
static void place_window(int nx, int ny);
static int wx, wy;
/* ---- app windows: userland programs own a pixel surface (syscalls 1030-1034); the kernel composes, focuses, moves and closes them ---- */
#define NAPP 8
struct gev { s32 type, a, b, c; };        /* type 1 mouse (a,b = client x,y; c = buttons), 2 key (a = byte), 3 close request, 4 wheel (a = delta) */
struct awin { int used, owner, x, y, w, h, min, fs; char title[32]; u32 *buf; struct gev q[64]; int qh, qt; };
static struct awin apps[NAPP];
#define AX0(a) ((a)->fs ? 0 : 1)            /* client origin inside the window frame; a fullscreen (borderless) window has no frame */
#define AY0(a) ((a)->fs ? 0 : TITLE_H)
static int aorder[NAPP], norder;           /* z-order, bottom -> top */
static int app_focus = -1, adrag = -1, adx, ady, acap = -1, alastx = -1, alasty = -1;
static void apps_after_term(void);
static int bar_top(void) { return TH.layout == 2; }
static int bar_y(void) { return bar_top() ? 0 : H - TB_H; }
static int wa_y0(void) { return bar_top() ? TB_H : 0; }          /* work area (windows, start menu) */
static int wa_y1(void) { return bar_top() ? H : H - TB_H; }
static void start_geom(int *sx, int *sw, int *tx) {
    if (TH.layout == 0) { *sx = W / 2 - 44; *sw = 36; }
    else if (TH.layout == 1) { *sx = 6; *sw = TH.style == 2 ? 88 : 36; }
    else { *sx = 12 + (int)strlen(TK_NAME " " TK_VERSION) * 8 + 16; *sw = 36; }
    *tx = *sx + *sw + 8;
}
/* CMOS real-time clock (BCD or binary, 12/24 h); g_tz_min shifts it (tz= in /etc/tk.conf) */
extern int g_tz_min;
static u8 cmos_rd(u8 r) { outb(0x70, r); return inb(0x71); }
static void rtc_now(int *hh, int *mm, int *dd, int *mo, int *yy) {
    for (int i = 0; i < 1000000 && (cmos_rd(0x0A) & 0x80); i++) __asm__ volatile("pause");
    int sec = cmos_rd(0), mi = cmos_rd(2), h = cmos_rd(4), d = cmos_rd(7), m = cmos_rd(8), y = cmos_rd(9), b = cmos_rd(0x0B);
    (void)sec;
    int pm = h & 0x80; h &= 0x7F;
    if (!(b & 4)) { mi = (mi & 15) + (mi >> 4) * 10; h = (h & 15) + (h >> 4) * 10; d = (d & 15) + (d >> 4) * 10; m = (m & 15) + (m >> 4) * 10; y = (y & 15) + (y >> 4) * 10; }
    if (!(b & 2)) h = (h % 12) + (pm ? 12 : 0);
    int tot = h * 60 + mi + g_tz_min;
    int dd2 = 0;
    while (tot >= 1440) { tot -= 1440; dd2++; }
    while (tot < 0) { tot += 1440; dd2--; }
    d += dd2;
    static const u8 dim[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int Y = 2000 + y;
    for (;;) {
        int mdays = dim[(m - 1) % 12] + (m == 2 && ((Y % 4 == 0 && Y % 100) || Y % 400 == 0));
        if (d > mdays) { d -= mdays; if (++m > 12) { m = 1; Y++; } }
        else if (d < 1) { if (--m < 1) { m = 12; Y--; } d += dim[m - 1] + (m == 2 && ((Y % 4 == 0 && Y % 100) || Y % 400 == 0)); }
        else break;
    }
    *hh = tot / 60; *mm = tot % 60; *dd = d; *mo = m; *yy = Y;
}
/* wallpaper: w*h RGB565, scaled to cover the screen (aspect ratio kept, centre-cropped), nearest-neighbour while painting.
 * 16 bits per pixel and a width/height cap keep it to ~2-4 MB; xmap[] makes the horizontal mapping a table lookup (no per-pixel divide). */
static u16 *wall, *xmap;
static int ww_, wh_;
static u64 wv_w, wv_h, wv_ox, wv_oy;
static inline u32 c565(u16 v) {
    u32 r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
    r = r << 3 | r >> 2; g = g << 2 | g >> 4; b = b << 3 | b >> 2;
    return swap ? b << 16 | g << 8 | r : r << 16 | g << 8 | b;
}
static void desk_rect(int x, int y, int w, int h) {
    if (x < 0) w += x, x = 0;
    if (y < 0) h += y, y = 0;
    if (x + w > W) w = W - x;
    if (y + h > H) h = H - y;
    if (w <= 0 || h <= 0) return;
    if (!wall || !xmap) { rect(x, y, w, h, TH.desk); return; }
    for (int j = 0; j < h; j++) {
        u32 *p = fb + (u64)(y + j) * S + x;
        const u16 *row = wall + (wv_oy + (u64)(y + j) * wv_h / H) * ww_;
        const u16 *xm = xmap + x;
        for (int i = 0; i < w; i++) p[i] = c565(row[xm[i]]);
    }
}
static void wall_prep(void) {
    if (!wall || !W) return;
    if (!xmap) xmap = kmalloc((u64)W * 2);
    if (!xmap) return;
    wv_w = ww_; wv_h = wh_; wv_ox = wv_oy = 0;
    if ((u64)W * wh_ > (u64)H * ww_) { wv_h = (u64)H * ww_ / W; wv_oy = (wh_ - wv_h) / 2; }
    else { wv_w = (u64)W * wh_ / H; wv_ox = (ww_ - wv_w) / 2; }
    for (int x = 0; x < W; x++) xmap[x] = (u16)(wv_ox + (u64)x * wv_w / W);
}
int gfx_set_wallpaper(int w, int h, const u32 *px) {
    if (w == 0) { u16 *o = wall; wall = NULL; if (o) kfree(o); return 0; }
    if (w < 16 || h < 16 || w > 1920 || h > 1080) return -22;
    u16 *n = kmalloc((u64)w * h * 2);
    if (!n) return -12;
    for (u64 i = 0, e = (u64)w * h; i < e; i++) {
        u32 p = px[i];
        n[i] = (u16)(((p >> 19) & 31) << 11 | ((p >> 10) & 63) << 5 | ((p >> 3) & 31));
    }
    u16 *o = wall; wall = n; ww_ = w; wh_ = h;
    wall_prep();
    if (o) kfree(o);
    return 0;
}
int gfx_set_theme(int t) {
    if (t == 1 && !CONFIG_DESK_BFDI_THEME) t = 0;
    if ((t == 0 || (t >= 3 && t <= 6)) && !CONFIG_DESK_WIN11_THEME) t = 2; /* every Windows look needs DESK_WIN11_THEME */
    theme = (t >= 0 && t < NTHEMES) ? t : 0;
    if (gui_on) place_window(wx, wy); /* the work area differs between layouts (bar on top vs bottom) */
    return 0;
}
/* ---- start menu entries (supplied by the userland launcher `tkapps`, which parses the .desktop files) ---- */
static char mname[MENU_MAX][40];
static int mcnt, mscroll, mhover = -1, msel = -1;
int gui_menu_set(const char *buf, int len) { /* buf: NUL separated names */
    mcnt = 0;
    for (int i = 0; i < len && mcnt < MENU_MAX;) {
        int n = (int)strlen(buf + i);
        if (n > 39) n = 39;
        memcpy(mname[mcnt], buf + i, (u64)n);
        mname[mcnt][n] = 0;
        mcnt++;
        i += (int)strlen(buf + i) + 1;
    }
    mscroll = 0;
    return mcnt;
}
int gui_menu_poll(void) { int s = msel; msel = -1; return s; }
#endif

static int can_draw(void);
static void cell_draw(int c, int r) {
    int i = r * cols + c;
    u16 v = cells[i];
    shown[i] = v;
    glyph(ox + c * 8, oy + r * 16, v & 0xFF, pal[(v >> 8) & 15], pal[(v >> 12) & 15]);
}
static void mark(int r0, int r1) { if (r0 < dlo) dlo = r0; if (r1 > dhi) dhi = r1; }
static void flush(void) { /* draw the cells that differ from the screen, once per write */
    if (dhi < dlo || !cells) { dlo = rows; dhi = -1; return; }
    if (can_draw())
        for (int r = dlo; r <= dhi && r < rows; r++)
            for (int c = 0; c < cols; c++)
                if (cells[r * cols + c] != shown[r * cols + c]) cell_draw(c, r);
    dlo = rows; dhi = -1;
#if TK_DESKTOP
    apps_after_term();
#endif
}
static void caret(int on) {
    if (!cells || !can_draw()) return;
    int x = cx >= cols ? cols - 1 : cx;
    u16 v = cells[cy * cols + x];
    if (!on) { cell_draw(x, cy); return; }
    if (!cursor_vis) return;
    glyph(ox + x * 8, oy + cy * 16, v & 0xFF, pal[(v >> 12) & 15], pal[(v >> 8) & 15]);
}
static void cells_draw_all(void) {
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++) cell_draw(c, r);
}

#if TK_DESKTOP
static int wx, wy, ww, wh;
static int mx, my, mshown, drag, dgx, dgy, pbtn, drag_pend;
static u64 drag_ms;
static u32 mbg[12 * 16];
static const u16 arrow[16] = {0x8000, 0xC000, 0xE000, 0xF000, 0xF800, 0xFC00, 0xFE00, 0xFF00,
                              0xFF80, 0xFFC0, 0xFC00, 0xDE00, 0x1E00, 0x0F00, 0x0F00, 0x0000};
static const u16 arrow_fill[16] = {0x0000, 0x0000, 0x4000, 0x6000, 0x7000, 0x7800, 0x7C00, 0x7E00,
                                   0x7F00, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000};

static void mouse_hide(void) {
    if (!mshown) return;
    for (int j = 0; j < 16; j++)
        for (int i = 0; i < 12; i++)
            if (mx + i < W && my + j < H) fb[(u64)(my + j) * S + mx + i] = mbg[j * 12 + i];
    mshown = 0;
}
static void mouse_show(void) {
    if (!gui_on || mshown || gui_hold) return;
    u32 b = cv(0x000000), w = cv(0xFFFFFF);
    for (int j = 0; j < 16; j++)
        for (int i = 0; i < 12; i++) {
            if (mx + i >= W || my + j >= H) continue;
            u32 *p = &fb[(u64)(my + j) * S + mx + i];
            mbg[j * 12 + i] = *p;
            if (arrow[j] & (0x8000 >> i)) *p = (arrow_fill[j] & (0x8000 >> i)) ? w : b;
        }
    mshown = 1;
}
static int can_draw(void) { return !gui_on || (win_vis && !gui_hold && !menu_open); }

/* rounded corner (radius 8): restore the wallpaper in the pixels outside the arc */
static const u8 corner[8] = {5, 3, 2, 1, 1, 0, 0, 0};
static void round_rect_corners(int x, int y, int w, int h) {
    for (int i = 0; i < 8; i++) {
        int k = corner[i];
        if (!k) continue;
        desk_rect(x, y + i, k, 1); desk_rect(x + w - k, y + i, k, 1);
        desk_rect(x, y + h - 1 - i, k, 1); desk_rect(x + w - k, y + h - 1 - i, k, 1);
    }
}
static void bar_draw(void) {
    if (!gui_on) return;
    const struct theme *t = &TH;
    int by = bar_y();
    rect(0, by, W, TB_H, t->bar);
    rect(0, bar_top() ? by + TB_H - 1 : by, W, 1, t->frame);
    if (t->layout != 1) text(12, by + 12, TK_NAME " " TK_VERSION, t->bar_dim, t->bar);
    int sx, sw, tx;
    start_geom(&sx, &sw, &tx);
    /* start button */
    u32 logo = t->style == 0 && t->layout == 1 ? t->bar_txt : t->accent;
    if (menu_open) rect(sx - 2, by + 3, sw, 34, t->menu_hi);
    if (t->style == 2) { /* XP: green "start" button */
        rect(sx - 2, by + 4, sw, 32, t->accent);
        for (int i = 0; i < 4; i++) rect(sx + 5 + (i & 1) * 7, by + 11 + (i >> 1) * 7, 6, 6, i == 0 ? 0xe8553a : i == 1 ? 0x7fc241 : i == 2 ? 0x3a8de8 : 0xf5c623);
        text(sx + 28, by + 12, "start", 0xffffff, t->accent);
    } else if (t->style == 1) { /* Win7: round blue orb */
        rect(sx, by + 4, 32, 32, t->accent); rect(sx + 3, by + 7, 26, 26, 0x1f6fb5);
        for (int i = 0; i < 4; i++) rect(sx + 9 + (i & 1) * 8, by + 12 + (i >> 1) * 8, 7, 7, 0xffffff);
    } else {
        for (int i = 0; i < 4; i++) rect(sx + 5 + (i & 1) * 11, by + 8 + (i >> 1) * 11, 10, 10, logo); /* Windows logo */
    }
    if (win_vis) rect(tx - 2, by + 3, 36, 34, t->menu_hi);
    rect(tx + 4, by + 9, 24, 20, t->title_txt == 0xffffff ? 0x303030 : 0x1f1f1f);
    text(tx + 6, by + 11, ">_", 0xffffff, t->title_txt == 0xffffff ? 0x303030 : 0x1f1f1f);
    rect(tx + (win_vis ? 8 : 12), by + 35, win_vis ? 16 : 8, 3, t->accent);
    for (int k = 0, n = 0; k < NAPP; k++) { /* one button per app window: a coloured tile with the title's first letter */
        if (!apps[k].used) continue;
        int bx = tx + 40 * (++n);
        static const u32 tile[6] = {0x0067c0, 0xc0392b, 0x2e8b57, 0x8e44ad, 0xd68910, 0x16a085};
        if (k == app_focus && !apps[k].min) rect(bx - 2, by + 3, 36, 34, t->menu_hi);
        rect(bx + 4, by + 9, 24, 20, tile[k % 6]);
        char l[2] = {apps[k].title[0], 0};
        text(bx + 12, by + 11, l, 0xffffff, tile[k % 6]);
        rect(bx + (apps[k].min ? 12 : 8), by + 35, apps[k].min ? 8 : 16, 3, t->accent);
    }
    /* clock (CMOS RTC): time over date, at the right edge */
    int ch, cm, cd, cmo, cy;
    rtc_now(&ch, &cm, &cd, &cmo, &cy);
    char tb[16], db[16], b[64];
    ksnprintf(tb, sizeof tb, "%02d:%02d", ch, cm);
    ksnprintf(db, sizeof db, "%02d.%02d.%04d", cd, cmo, cy);
    u64 s = uptime_ms() / 1000;
    ksnprintf(b, sizeof b, "RAM %d MB  up %02d:%02d", (int)(mem_used_bytes() >> 20), (int)(s / 60 % 100), (int)(s % 60));
    if (t->layout == 2) { /* 0.1.x: uptime + RAM at the right, the clock in the middle */
        text(W - 12 - (int)strlen(b) * 8, by + 12, b, t->bar_txt, t->bar);
        text(W / 2 - 40, by + 4, tb, t->bar_txt, t->bar);
        text(W / 2 - 40 - 20, by + 20, db, t->bar_dim, t->bar);
    } else {
        text(W - 12 - 80 + 20, by + 4, tb, t->bar_txt, t->bar);
        text(W - 12 - 80, by + 20, db, t->bar_dim, t->bar);
        text(W - 12 - 80 - 16 - (int)strlen(b) * 8, by + 12, b, t->bar_dim, t->bar);
    }
}
static void window_draw(void) {
    if (!gui_on) { cells_draw_all(); return; }
    if (!win_vis) return;
    const struct theme *t = &TH;
    rect(wx, wy, ww, wh, t->frame);
    rect(wx + 1, wy + 1, ww - 2, TITLE_H - 1, t->title);
    rect(wx + 8, wy + 8, 14, 14, 0x1f1f1f);
    text(wx + 10, wy + 7, ">", 0x6bf0a0, 0x1f1f1f);
    text(wx + 30, wy + 7, "tksh - " TK_NAME, t->title_txt, t->title);
    rect(wx + ww - 100, wy + 14, 10, 1, t->title_txt);                           /* minimise */
    rect(wx + ww - 64, wy + 9, 10, 10, t->title_txt); rect(wx + ww - 63, wy + 10, 8, 8, t->title); /* maximise (look only) */
    for (int i = 0; i < 10; i++) { rect(wx + ww - 28 + i, wy + 9 + i, 1, 1, t->title_txt); rect(wx + ww - 19 - i, wy + 9 + i, 1, 1, t->title_txt); } /* close */
    rect(wx + 1, wy + TITLE_H, ww - 2, wh - TITLE_H - 1, pal[0]);
    round_rect_corners(wx, wy, ww, wh);
    cells_draw_all();
}
/* ---- start menu ---- */
#define MENU_W 380
#define MENU_ROW 34
static void menu_geom(int *x, int *y, int *w, int *h, int *rows_vis) {
    *w = MENU_W; *x = TH.layout == 0 ? (W - *w) / 2 : 6;
    int avail = wa_y1() - wa_y0() - 16 - 8;
    int hh = 40 + mcnt * MENU_ROW + 56;
    if (hh > avail) hh = avail;
    if (hh < 200) hh = 200;
    *h = hh; *y = bar_top() ? TB_H + 8 : H - TB_H - 8 - hh;
    *rows_vis = (hh - 40 - 56) / MENU_ROW;
}
static void menu_draw(void) {
    if (!menu_open) return;
    const struct theme *t = &TH;
    int x, y, w, h, rv;
    menu_geom(&x, &y, &w, &h, &rv);
    rect(x, y, w, h, t->frame);
    rect(x + 1, y + 1, w - 2, h - 2, t->menu);
    text(x + 20, y + 12, "Applications", t->menu_txt, t->menu);
    if (!mcnt) text(x + 20, y + 52, "No applications found", t->menu_txt, t->menu);
    for (int i = 0; i < rv && mscroll + i < mcnt; i++) {
        int k = mscroll + i, ry = y + 40 + i * MENU_ROW;
        u32 bg = k == mhover ? t->menu_hi : t->menu;
        rect(x + 8, ry, w - 16, MENU_ROW - 2, bg);
        u32 h2 = 0; for (const char *c = mname[k]; *c; c++) h2 = h2 * 31 + (u8)*c;
        static const u32 tile[6] = {0x0067c0, 0xc0392b, 0x2e8b57, 0x8e44ad, 0xd68910, 0x16a085};
        rect(x + 16, ry + 5, 22, 22, tile[h2 % 6]);
        char l[2] = {mname[k][0] >= 'a' && mname[k][0] <= 'z' ? (char)(mname[k][0] - 32) : mname[k][0], 0};
        text(x + 23, ry + 7, l, 0xffffff, tile[h2 % 6]);
        text(x + 48, ry + 8, mname[k], t->menu_txt, bg);
    }
    if (mcnt > rv) { /* scroll hint */
        text(x + w - 28, y + 12, mscroll > 0 ? "^" : " ", t->menu_txt, t->menu);
        text(x + w - 28, y + h - 76, mscroll + rv < mcnt ? "v" : " ", t->menu_txt, t->menu);
    }
    rect(x + 1, y + h - 52, w - 2, 1, t->frame);
    text(x + 20, y + h - 34, "root", t->menu_txt, t->menu);
    rect(x + w - 190, y + h - 42, 82, 30, t->menu_hi); text(x + w - 182, y + h - 34, "Restart", t->menu_txt, t->menu_hi);
    rect(x + w - 100, y + h - 42, 90, 30, t->menu_hi); text(x + w - 92, y + h - 34, "Shut down", t->menu_txt, t->menu_hi);
}
static void awin_geom(int i, int *x, int *y, int *w, int *h) {
    *x = apps[i].x; *y = apps[i].y;
    if (apps[i].fs) { *w = apps[i].w; *h = apps[i].h; return; }
    *w = apps[i].w + 2; *h = apps[i].h + TITLE_H + 1;
}
/* topmost visible fullscreen app (device profiles: launcher), or -1 */
static int fs_top(void) {
    for (int z = norder - 1; z >= 0; z--) { struct awin *a = &apps[aorder[z]]; if (a->used && !a->min) return a->fs ? aorder[z] : -1; }
    return -1;
}
static void awin_blit(int i, int r0, int r1) { /* client rows [r0, r1) */
    struct awin *a = &apps[i];
    for (int r = r0; r < r1; r++) {
        int sy = a->y + AY0(a) + r;
        if (sy < 0 || sy >= H) continue;
        for (int c = 0; c < a->w; c++) {
            int sx = a->x + AX0(a) + c;
            if (sx >= 0 && sx < W) fb[(u64)sy * S + sx] = cv(a->buf[r * a->w + c]);
        }
    }
}
static void awin_draw(int i) {
    struct awin *a = &apps[i];
    if (!a->used || a->min) return;
    if (a->fs) { awin_blit(i, 0, a->h); return; }
    const struct theme *t = &TH;
    int x, y, w, h; awin_geom(i, &x, &y, &w, &h);
    rect(x, y, w, h, t->frame);
    rect(x + 1, y + 1, w - 2, TITLE_H - 1, t->title);
    text(x + 10, y + 7, a->title, t->title_txt, t->title);
    rect(x + w - 100, y + 14, 10, 1, t->title_txt);
    for (int k = 0; k < 10; k++) { rect(x + w - 28 + k, y + 9 + k, 1, 1, t->title_txt); rect(x + w - 19 - k, y + 9 + k, 1, 1, t->title_txt); }
    awin_blit(i, 0, a->h);
    round_rect_corners(x, y, w, h);
}
static void apps_draw(void) { for (int k = 0; k < norder; k++) awin_draw(aorder[k]); }
static int term_overlaps_app(void) {
    for (int k = 0; k < NAPP; k++) {
        if (!apps[k].used || apps[k].min) continue;
        int x, y, w, h; awin_geom(k, &x, &y, &w, &h);
        if (x < wx + ww && x + w > wx && y < wy + wh && y + h > wy) return 1;
    }
    return 0;
}
static void apps_after_term(void) { if (gui_on && win_vis && norder && term_overlaps_app() && can_draw()) apps_draw(); }
static void order_raise(int i) {
    int p = -1; for (int k = 0; k < norder; k++) if (aorder[k] == i) p = k;
    if (p < 0) { aorder[norder++] = i; return; }
    for (int k = p; k < norder - 1; k++) aorder[k] = aorder[k + 1];
    aorder[norder - 1] = i;
}
static void order_remove(int i) {
    int p = -1; for (int k = 0; k < norder; k++) if (aorder[k] == i) p = k;
    if (p < 0) return;
    for (int k = p; k < norder - 1; k++) aorder[k] = aorder[k + 1];
    norder--;
}
static void aev(int i, int type, int a, int b, int c) {
    struct awin *w = &apps[i]; int n = (w->qt + 1) % 64;
    if (n == w->qh) return;
    w->q[w->qt].type = type; w->q[w->qt].a = a; w->q[w->qt].b = b; w->q[w->qt].c = c; w->qt = n;
}
/* animation: an outline moving/growing from rectangle 0 to rectangle 1 (window open/close, start menu, minimise) */
static void anim_rect(int x0, int y0, int w0, int h0, int x1, int y1, int w1, int h1) {
    if (!gui_on) return;
    const int steps = 7;
    for (int s = 1; s <= steps; s++) {
        int x = x0 + (x1 - x0) * s / steps, y = y0 + (y1 - y0) * s / steps, w = w0 + (w1 - w0) * s / steps, h = h0 + (h1 - h0) * s / steps;
        if (w < 4 || h < 4) continue;
        u64 e = uptime_ms() + 9; while (uptime_ms() < e) cpu_relax();
        rect(x, y, w, 2, TH.accent); rect(x, y + h - 2, w, 2, TH.accent); rect(x, y, 2, h, TH.accent); rect(x + w - 2, y, 2, h, TH.accent);
    }
}
static void desktop_draw(void) {
    if (gui_on) desk_rect(0, 0, W, H);
    bar_draw();
    window_draw();
    apps_draw();
    menu_draw();
}
static void place_window(int nx, int ny) {
    int maxy = wa_y1() - wh, maxx = W - ww;
    if (ny > maxy) ny = maxy;
    if (nx > maxx) nx = maxx;
    if (nx < 0) nx = 0;
    if (ny < wa_y0()) ny = wa_y0();
    wx = nx; wy = ny;
    ox = wx + 5; oy = wy + TITLE_H;
}
#else
static int can_draw(void) { return 1; }
#define mouse_hide() ((void)0)
#define mouse_show() ((void)0)
static void desktop_draw(void) { cells_draw_all(); }
#endif
static void term_reset(void) {
    fgc = 7; bgc = 0; bold = rev = 0; cursor_vis = 1;
    esc_state = 0; esc_str = 0; g0_gfx = 0; utf_left = 0;
    rtop = 0; rbot = rows - 1;
    cx = cy = svx = svy = 0;
}
/* console geometry: the whole screen (boot console, server mode) */
static void geometry_console(void) {
    cols = W / 8; rows = H / 16; ox = oy = 0;
}
#if TK_DESKTOP
/* desktop geometry: a window with an 80x30 terminal */
static void geometry_desktop(void) {
    cols = (W - 40) / 8; if (cols > 80) cols = 80;
    rows = (H - TB_H - TITLE_H - 40) / 16; if (rows > 30) rows = 30;
    ww = cols * 8 + 10; wh = rows * 16 + TITLE_H + 6;
    place_window((W - ww) / 2, wa_y0() + (wa_y1() - wa_y0() - wh) / 2);
    mx = W / 2; my = H / 2;
}
#endif
/* The machine always boots into the full-screen text console, so the boot log looks the same in server and desktop
 * mode. With mode=desktop, init calls gui_start() once it has reached its final target and the desktop replaces it. */
void gui_init(struct bootinfo *bi, int gui) {
    fb = (u32 *)bi->fb_base; W = bi->fb_w; H = bi->fb_h; S = bi->fb_stride;
    swap = !bi->fb_bgr;
#if TK_DESKTOP
    gui_on = 0;
    gui_want = gui;
#else
    (void)gui;
#endif
    if (!fb || !W) { cells = NULL; return; }
    geometry_console();
    u64 need = (u64)cols * rows;
    if (need < 80 * 30) need = 80 * 30;
    cells = page_alloc_contig((need * 4 + 4095) / 4096);
    if (!cells) return;
    cells_cap = need;
    shown = cells + need;
    term_reset();
    for (int i = 0; i < cols * rows; i++) cells[i] = ' ' | (7 << 8);
    rect(0, 0, W, H, pal[0]);
    desktop_draw();
    caret(1); caret_on = 1;
}
#if TK_DESKTOP
void gui_start(void) {
    if (gui_on && !win_vis) { win_vis = 1; desktop_draw(); caret(1); return; } /* respawned console shell: reopen the terminal window */
    if (!gui_want || gui_on || !cells) return;
    mouse_hide();
    gui_on = 1;
    geometry_desktop();
    term_reset();
    for (int i = 0; i < cols * rows; i++) cells[i] = ' ' | (7 << 8);
    dlo = rows; dhi = -1;
    desktop_draw();
    caret(1);
    mouse_show();
}
#endif
/* ---------------- terminal emulation (VT100/ECMA-48 subset that TERM=linux and xterm programs use) ---------------- */
static u16 blank(void) { return (u16)(' ' | (fgc << 8) | (bgc << 12)); }
static void row_clear(int r, int c0, int c1) { /* [c0, c1) */
    if (c0 < 0) c0 = 0;
    if (c1 > cols) c1 = cols;
    for (int c = c0; c < c1; c++) cells[r * cols + c] = blank();
    mark(r, r);
}
static void row_redraw(int r) { mark(r, r); }
/* scroll rows [t, b] up by n lines (n > 0) or down (n < 0); only the cells change here, flush() draws them */
static void region_scroll(int t, int b, int n) {
    int h = b - t + 1;
    if (h <= 0 || n == 0) return;
    int k = n > 0 ? n : -n;
    if (k > h) k = h;
    if (k < h) {
        if (n > 0) memmove(cells + t * cols, cells + (t + k) * cols, (u64)cols * (h - k) * 2);
        else memmove(cells + (t + k) * cols, cells + t * cols, (u64)cols * (h - k) * 2);
    }
    int c0 = n > 0 ? b - k + 1 : t, c1 = n > 0 ? b + 1 : t + k;
    for (int r = c0; r < c1; r++) row_clear(r, 0, cols);
    mark(t, b);
}
static void linefeed(void) {
    if (cy == rbot) region_scroll(rtop, rbot, 1);
    else if (cy < rows - 1) cy++;
}
static void revindex(void) {
    if (cy == rtop) region_scroll(rtop, rbot, -1);
    else if (cy > 0) cy--;
}

/* box-drawing / DEC special graphics -> the closest ASCII for our 8x16 font */
static int gfx_map(int c) {
    switch (c) {
    case 'q': return '-'; case 'x': return '|'; case 'l': case 'k': case 'm': case 'j': case 'n': case 't': case 'u':
    case 'v': case 'w': case '`': return '+'; case 'a': return '#'; case 'f': return 'o'; case 'g': return '+';
    case '~': return '.'; case 'o': case 'p': case 'r': case 's': return '-'; case 'y': return '<'; case 'z': return '>';
    case '{': return 'p'; case '|': return '!'; case '}': return 'L'; case '0': return '#'; case ',': return '<';
    case '+': return '>'; case '-': return '^'; case '.': return 'v'; case 'h': return '#'; case 'i': return '#';
    }
    return c;
}
static int cp_to_ascii(int cp) {
    if (cp >= 0x2500 && cp <= 0x257F) {
        if ((cp >= 0x2500 && cp <= 0x2503) || cp == 0x254C || cp == 0x254D || (cp >= 0x2550 && cp <= 0x2551)) return (cp & 1) ? '|' : '-';
        return '+';
    }
    switch (cp) {
    case 0x2018: case 0x2019: return '\''; case 0x201C: case 0x201D: return '"'; case 0x2013: case 0x2014: case 0x2212: return '-';
    case 0x2022: case 0x25CF: case 0x00B7: return '*'; case 0x2026: return '.'; case 0x00A0: return ' ';
    case 0x2190: return '<'; case 0x2192: return '>'; case 0x2191: return '^'; case 0x2193: return 'v';
    case 0x2588: case 0x2593: case 0x2592: case 0x2591: case 0x25A0: return '#';
    case 0xFEFF: case 0x200B: return 0;
    }
    return cp < 128 ? cp : '?';
}

static void put_cell(int c) {
    if (cx >= cols) { cx = 0; linefeed(); }
    int f = (bold && fgc < 8) ? fgc + 8 : fgc, b = bgc;
    if (rev) { int t = f; f = b; b = t; }
    cells[cy * cols + cx] = (u16)(c | (f << 8) | (b << 12));
    mark(cy, cy);
    cx++;
}

static void put(int c) {
    switch (c) {
    case '\n': case 11: case 12: linefeed(); return; /* the tty layer already turned LF into CR LF when ONLCR is on */
    case '\r': cx = 0; return;
    case '\b': if (cx >= cols) cx = cols - 1; if (cx > 0) cx--; return;
    case '\t': { int n = (cx + 8) & ~7; cx = n >= cols ? cols - 1 : n; return; }
    case 7: case 14: case 15: case 0: return;
    }
    if (c < 32 || c == 127) return;
    if (c >= 0x80) { /* UTF-8 */
        if (c >= 0xC0) {
            utf_left = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
            utf_cp = c & (0x3F >> utf_left);
            return;
        }
        if (!utf_left) return;
        utf_cp = (utf_cp << 6) | (c & 0x3F);
        if (--utf_left) return;
        c = cp_to_ascii(utf_cp);
        if (!c) return;
    } else if (g0_gfx) c = gfx_map(c);
    if (c < 32 || c > 126) c = '?';
    put_cell(c);
}

static int map256(int n) { /* xterm 256-colour index -> our 16-colour palette */
    if (n < 16) return n;
    int r, g, b;
    if (n >= 232) { int l = n - 232; return l < 6 ? 0 : l < 12 ? 8 : l < 18 ? 7 : 15; }
    n -= 16; r = n / 36; g = n / 6 % 6; b = n % 6;
    int i = (r >= 3 ? 1 : 0) | (g >= 3 ? 2 : 0) | (b >= 3 ? 4 : 0);
    if (!i) return (r | g | b) ? 8 : 0;
    return (r >= 4 || g >= 4 || b >= 4) ? i + 8 : i;
}
static int mapRGB(int r, int g, int b) {
    int i = (r >= 128 ? 1 : 0) | (g >= 128 ? 2 : 0) | (b >= 128 ? 4 : 0);
    if (!i) return (r | g | b) >= 64 ? 8 : 0;
    return (r >= 192 || g >= 192 || b >= 192) ? i + 8 : i;
}

static void sgr(void) {
    int n = esc_np ? esc_np : 1;
    for (int i = 0; i < n; i++) {
        int p = esc_p[i];
        if (p == 0) { fgc = 7; bgc = 0; bold = rev = 0; }
        else if (p == 1) bold = 1;
        else if (p == 22) bold = 0;
        else if (p == 7) rev = 1;
        else if (p == 27) rev = 0;
        else if (p >= 30 && p <= 37) fgc = p - 30;
        else if (p >= 90 && p <= 97) fgc = p - 90 + 8;
        else if (p >= 40 && p <= 47) bgc = p - 40;
        else if (p >= 100 && p <= 107) bgc = p - 100 + 8;
        else if (p == 39) fgc = 7;
        else if (p == 49) bgc = 0;
        else if ((p == 38 || p == 48) && i + 1 < n) {
            int c = -1;
            if (esc_p[i + 1] == 5 && i + 2 < n) { c = map256(esc_p[i + 2]); i += 2; }
            else if (esc_p[i + 1] == 2 && i + 4 < n) { c = mapRGB(esc_p[i + 2], esc_p[i + 3], esc_p[i + 4]); i += 4; }
            else i = n;
            if (c >= 0) { if (p == 38) fgc = c; else bgc = c; }
        }
    }
}

static void reply(const char *r) { while (*r) kbd_push_key((u8)*r++); }
static void reply_num(int a, int b) { /* ESC [ a ; b R */
    char t[24]; int n = 0;
    t[n++] = 0x1b; t[n++] = '[';
    char d[8]; int k = 0; for (int v = a; v || !k; v /= 10) d[k++] = (char)('0' + v % 10); while (k) t[n++] = d[--k];
    t[n++] = ';';
    for (int v = b; v || !k; v /= 10) d[k++] = (char)('0' + v % 10); while (k) t[n++] = d[--k];
    t[n++] = 'R'; t[n] = 0; reply(t);
}
static int arg(int i, int dflt) { return (i < esc_np && esc_p[i]) ? esc_p[i] : dflt; }

static void csi(int fin) {
    int a = arg(0, 1);
    if (cx >= cols && fin != 'm') cx = cols - 1;
    if (esc_priv == '?') { /* DEC private modes */
        if (fin == 'h' || fin == 'l')
            for (int i = 0; i < (esc_np ? esc_np : 1); i++)
                if (esc_p[i] == 25) cursor_vis = fin == 'h';
        return;
    }
    if (esc_priv || esc_inter) return;
    switch (fin) {
    case 'm': sgr(); break;
    case 'H': case 'f': cy = arg(0, 1) - 1; cx = arg(1, 1) - 1; if (cy >= rows) cy = rows - 1; if (cx >= cols) cx = cols - 1; break;
    case 'A': case 'F': cy -= a; if (cy < rtop && cy + a >= rtop) cy = rtop; if (cy < 0) cy = 0; if (fin == 'F') cx = 0; break;
    case 'B': case 'E': cy += a; if (cy > rbot && cy - a <= rbot) cy = rbot; if (cy >= rows) cy = rows - 1; if (fin == 'E') cx = 0; break;
    case 'C': case 'a': cx += a; if (cx >= cols) cx = cols - 1; break;
    case 'D': cx -= a; if (cx < 0) cx = 0; break;
    case 'G': case '`': cx = a - 1; if (cx >= cols) cx = cols - 1; break;
    case 'd': cy = a - 1; if (cy >= rows) cy = rows - 1; break;
    case 'J': {
        int m = esc_np ? esc_p[0] : 0;
        if (m == 0) { row_clear(cy, cx, cols); for (int r = cy + 1; r < rows; r++) row_clear(r, 0, cols); }
        else if (m == 1) { for (int r = 0; r < cy; r++) row_clear(r, 0, cols); row_clear(cy, 0, cx + 1); }
        else if (m == 2 || m == 3) for (int r = 0; r < rows; r++) row_clear(r, 0, cols);
        break;
    }
    case 'K': {
        int m = esc_np ? esc_p[0] : 0;
        if (m == 0) row_clear(cy, cx, cols); else if (m == 1) row_clear(cy, 0, cx + 1); else if (m == 2) row_clear(cy, 0, cols);
        break;
    }
    case 'L': if (cy >= rtop && cy <= rbot) region_scroll(cy, rbot, -a); break;
    case 'M': if (cy >= rtop && cy <= rbot) region_scroll(cy, rbot, a); break;
    case 'S': region_scroll(rtop, rbot, a); break;
    case 'T': region_scroll(rtop, rbot, -a); break;
    case 'P': {
        if (a > cols - cx) a = cols - cx;
        memmove(&cells[cy * cols + cx], &cells[cy * cols + cx + a], (u64)(cols - cx - a) * 2);
        for (int c = cols - a; c < cols; c++) cells[cy * cols + c] = blank();
        row_redraw(cy);
        break;
    }
    case '@': {
        if (a > cols - cx) a = cols - cx;
        memmove(&cells[cy * cols + cx + a], &cells[cy * cols + cx], (u64)(cols - cx - a) * 2);
        for (int c = cx; c < cx + a; c++) cells[cy * cols + c] = blank();
        row_redraw(cy);
        break;
    }
    case 'X': row_clear(cy, cx, cx + a); break;
    case 'r': {
        int t = arg(0, 1) - 1, b = arg(1, rows) - 1;
        if (b >= rows) b = rows - 1;
        if (t < b) { rtop = t; rbot = b; cx = 0; cy = 0; }
        break;
    }
    case 's': svx = cx; svy = cy; break;
    case 'u': cx = svx; cy = svy; break;
    case 'n': if (arg(0, 0) == 6) reply_num(cy + 1, cx + 1); else if (arg(0, 0) == 5) reply("\x1b[0n"); break; /* DSR */
    case 'c': if (arg(0, 0) == 0) reply("\x1b[?6c"); break; /* DA: VT102, like the Linux console */
    }
}

static void esc_final(int c) { /* ESC <c> */
    switch (c) {
    case 'c': { /* RIS: full reset */
        term_reset();
        for (int r = 0; r < rows; r++) row_clear(r, 0, cols);
        break;
    }
    case 'D': linefeed(); break;
    case 'E': cx = 0; linefeed(); break;
    case 'M': revindex(); break;
    case '7': svx = cx; svy = cy; break;
    case '8': cx = svx; cy = svy; break;
    }
}

void term_write(const char *s, int n) {
    if (!cells) return;
    mouse_hide();
    caret(0);
    for (int i = 0; i < n; i++) {
        u8 ch = (u8)s[i];
        if (ch == 0x18 || ch == 0x1a) { esc_state = 0; continue; } /* CAN / SUB abort a sequence */
        switch (esc_state) {
        case 0: /* ground */
            if (ch == 0x1b) esc_state = 1; else put(ch);
            break;
        case 1: /* after ESC */
            if (ch == '[') { esc_state = 2; esc_np = 0; esc_priv = 0; esc_inter = 0; for (int k = 0; k < 16; k++) esc_p[k] = 0; }
            else if (ch == ']' || ch == 'P' || ch == '^' || ch == '_' || ch == 'X') esc_state = 4; /* OSC / DCS / PM / APC / SOS: swallow */
            else if (ch == '(') esc_state = 5;
            else if (ch == ')' || ch == '*' || ch == '+' || ch == '#' || ch == '%' || ch == ' ') esc_state = 6; /* one more byte */
            else { esc_final(ch); esc_state = 0; }
            break;
        case 2: /* CSI */
            if (ch >= '0' && ch <= '9') {
                if (esc_np == 0) esc_np = 1;
                if (esc_np <= 16) { int v = esc_p[esc_np - 1] * 10 + (ch - '0'); esc_p[esc_np - 1] = v > 16383 ? 16383 : v; }
            } else if (ch == ';' || ch == ':') {
                if (esc_np == 0) esc_np = 1;
                if (esc_np < 16) esc_np++;
            } else if (ch >= '<' && ch <= '?') esc_priv = ch;
            else if (ch >= 0x20 && ch <= 0x2F) esc_inter = ch;
            else if (ch >= 0x40 && ch <= 0x7E) { csi(ch); esc_state = 0; }
            else if (ch == 0x1b) esc_state = 1;
            else if (ch < 0x20) put(ch); /* control characters inside a sequence still act */
            else esc_state = 0;
            break;
        case 4: /* string: ends at BEL or ESC \ */
            if (ch == 7) esc_state = 0;
            else if (ch == 0x1b) esc_state = 7;
            break;
        case 7: esc_state = ch == '\\' ? 0 : 4; break;
        case 5: /* ESC ( x : G0 charset */
            g0_gfx = ch == '0' || ch == '2';
            esc_state = 0;
            break;
        case 6: esc_state = 0; break;
        default: esc_state = 0;
        }
    }
    flush();
    caret(1);
    mouse_show();
}

/* same, but LF is expanded to CR LF (kernel messages and tty output with ONLCR) */
void term_write_nl(const char *s, int n) {
    int st = 0;
    for (int i = 0; i < n; i++)
        if (s[i] == '\n') {
            if (i > st) term_write(s + st, i - st);
            term_write("\r\n", 2);
            st = i + 1;
        }
    if (n > st) term_write(s + st, n - st);
}

void term_size(int *c, int *r) { *c = cols; *r = rows; }

#if TK_DESKTOP
static void expose(int x, int y, int w, int h, int nx, int ny) { /* repaint what a window moved from (x,y) to (nx,ny) uncovered */
    int top = ny - y; if (top > h) top = h;
    if (top > 0) desk_rect(x, y, w, top);
    if (ny + h < y + h) { int sy = ny + h > y ? ny + h : y; desk_rect(x, sy, w, y + h - sy); }
    int y0 = y > ny ? y : ny, y1 = y + h < ny + h ? y + h : ny + h;
    if (y1 > y0) {
        if (nx > x) desk_rect(x, y0, nx - x > w ? w : nx - x, y1 - y0);
        if (nx + w < x + w) { int sx = nx + w > x ? nx + w : x; desk_rect(sx, y0, x + w - sx, y1 - y0); }
    }
}
static int drag_tx, drag_ty;
static void drag_apply(void) {
    drag_pend = 0;
    int ox0 = wx, oy0 = wy;
    mouse_hide();
    place_window(drag_tx, drag_ty);
    if (wx != ox0 || wy != oy0) {
        window_draw();                       /* the window at its new place first ... */
        expose(ox0, oy0, ww, wh, wx, wy);    /* ... then only the wallpaper strips it uncovered (nothing is repainted twice) */
        caret(1);
    }
    mouse_show();
    drag_ms = uptime_ms();
}
static void menu_close(void) { menu_open = 0; mhover = -1; desktop_draw(); dlo = rows; dhi = -1; caret(1); }
static void menu_toggle(void) {
    if (menu_open) { menu_close(); return; }
    menu_open = 1; mhover = -1;
    bar_draw();
    menu_draw();
}
static void click(int x, int y) {
    { int ft = fs_top(); if (ft >= 0) { acap = ft; alastx = -1; aev(ft, 1, x, y, 1); return; } } /* fullscreen app: it gets every click */
    int sx, sw, tx, by = bar_y();
    start_geom(&sx, &sw, &tx);
    if (menu_open) {
        int mxx, myy, mw, mh, rv;
        menu_geom(&mxx, &myy, &mw, &mh, &rv);
        if (x >= mxx && x < mxx + mw && y >= myy && y < myy + mh) {
            int sel = -1;
            if (y >= myy + mh - 42 && y < myy + mh - 12) {
                if (x >= mxx + mw - 190 && x < mxx + mw - 108) sel = 1001;       /* restart */
                else if (x >= mxx + mw - 100 && x < mxx + mw - 10) sel = 1000;   /* shut down */
            } else if (y >= myy + 40 && y < myy + 40 + rv * MENU_ROW) {
                int k = mscroll + (y - myy - 40) / MENU_ROW;
                if (k < mcnt) sel = k;
            }
            if (sel >= 0) { msel = sel; menu_close(); }
            return;
        }
        menu_close();
        if (y >= by && y < by + TB_H && x >= sx - 2 && x < sx + sw - 2) return; /* a click on the start button just closes the menu */
    }
    if (y >= by && y < by + TB_H) {
        if (x >= sx - 2 && x < sx + sw - 2) menu_toggle();
        else if (x >= tx - 2 && x < tx + 34) {
            if (!win_vis) anim_rect(tx, by, 30, 30, wx, wy, ww, wh); else anim_rect(wx, wy, ww, wh, tx, by, 30, 30);
            win_vis = !win_vis;
            if (win_vis) app_focus = -1;
            desktop_draw();
            if (win_vis) caret(1);
        } else {
            for (int k = 0, n = 0; k < NAPP; k++) {
                if (!apps[k].used) continue;
                int bx = tx + 40 * (++n);
                if (x < bx - 2 || x >= bx + 34) continue;
                if (apps[k].min || app_focus != k) { if (apps[k].min) anim_rect(bx, by, 30, 30, apps[k].x, apps[k].y, apps[k].w + 2, apps[k].h + TITLE_H + 1); apps[k].min = 0; order_raise(k); app_focus = k; }
                else { anim_rect(apps[k].x, apps[k].y, apps[k].w + 2, apps[k].h + TITLE_H + 1, bx, by, 30, 30); apps[k].min = 1; app_focus = -1; }
                desktop_draw();
                return;
            }
        }
        return;
    }
    for (int z = norder - 1; z >= 0; z--) { /* app windows, topmost first */
        int k = aorder[z];
        struct awin *a = &apps[k];
        int ax, ay, aw, ah; awin_geom(k, &ax, &ay, &aw, &ah);
        if (!a->used || a->min || x < ax || x >= ax + aw || y < ay || y >= ay + ah) continue;
        if (app_focus != k || z != norder - 1) { order_raise(k); app_focus = k; desktop_draw(); }
        if (y < ay + TITLE_H) {
            if (x >= ax + aw - 36) { int ow = a->owner; anim_rect(ax, ay, aw, ah, ax + aw / 2, ay + ah / 2, 4, 4); aev(k, 3, 0, 0, 0); gui_win_close(k); if (ow > 1) kill_task_group(ow, SIGTERM); }
            else if (x >= ax + aw - 108 && x < ax + aw - 72) { anim_rect(ax, ay, aw, ah, W / 2, by, 30, 30); a->min = 1; app_focus = -1; desktop_draw(); }
            else { adrag = k; adx = x - ax; ady = y - ay; }
        } else { acap = k; alastx = -1; aev(k, 1, x - ax - 1, y - ay - TITLE_H, 1); }
        return;
    }
    if (win_vis && x >= wx && x < wx + ww && y >= wy && y < wy + wh && app_focus >= 0) { app_focus = -1; desktop_draw(); caret(1); }
    if (win_vis && x >= wx && x < wx + ww && y >= wy && y < wy + TITLE_H) {
        if (x >= wx + ww - 36 || (x >= wx + ww - 108 && x < wx + ww - 72)) {
            if (x >= wx + ww - 36) tty_hangup(); /* X: close the terminal's programs, tkinit starts a fresh shell */
            win_vis = 0; desktop_draw(); return;
        } /* close / minimise */
        drag = 1; dgx = x - wx; dgy = y - wy;
    }
}
void gui_mouse(int dx, int dy, int btn) {
    if (!gui_on || !cells || gui_hold) return;
    int nmx = mx + dx, nmy = my + dy;
    if (nmx < 0) nmx = 0;
    if (nmy < 0) nmy = 0;
    if (nmx > W - 1) nmx = W - 1;
    if (nmy > H - 1) nmy = H - 1;
    int down = (btn & 1) && !(pbtn & 1);
    pbtn = btn;
    mouse_hide();
    mx = nmx; my = nmy;
    if (down) click(mx, my);
    if (menu_open) { /* hover highlight */
        int xx, yy, w, h, rv;
        menu_geom(&xx, &yy, &w, &h, &rv);
        int k = -1;
        if (mx >= xx && mx < xx + w && my >= yy + 40 && my < yy + 40 + rv * MENU_ROW) k = mscroll + (my - yy - 40) / MENU_ROW;
        if (k >= mcnt) k = -1;
        if (k != mhover) { mhover = k; menu_draw(); }
    }
    if (adrag >= 0 && apps[adrag].used) {
        if (btn & 1) {
            int nx = mx - adx, ny = my - ady;
            if (ny < wa_y0()) ny = wa_y0();
            if (ny > wa_y1() - 40) ny = wa_y1() - 40;
            if (nx != apps[adrag].x || ny != apps[adrag].y) { apps[adrag].x = nx; apps[adrag].y = ny; desktop_draw(); }
        } else adrag = -1;
    } else adrag = -1;
    if (acap >= 0 && apps[acap].used) { /* button held inside an app window: motion and release go to it */
        int ax, ay, aw, ah; awin_geom(acap, &ax, &ay, &aw, &ah);
        int cx2 = mx - ax - AX0(&apps[acap]), cy2 = my - ay - AY0(&apps[acap]);
        if (cx2 != alastx || cy2 != alasty || !(btn & 1)) aev(acap, 1, cx2, cy2, btn & 1);
        alastx = cx2; alasty = cy2;
        if (!(btn & 1)) acap = -1;
    } else if (app_focus >= 0 && apps[app_focus].used && !apps[app_focus].min) { /* hover */
        int ax, ay, aw, ah; awin_geom(app_focus, &ax, &ay, &aw, &ah);
        int cx2 = mx - ax - AX0(&apps[app_focus]), cy2 = my - ay - AY0(&apps[app_focus]);
        if (cx2 >= 0 && cy2 >= 0 && cx2 < apps[app_focus].w && cy2 < apps[app_focus].h && (cx2 != alastx || cy2 != alasty)) { aev(app_focus, 1, cx2, cy2, 0); alastx = cx2; alasty = cy2; }
    }
    if (!(btn & 1)) { if (drag && drag_pend) drag_apply(); drag = 0; }
    if (drag) {
        drag_tx = mx - dgx; drag_ty = my - dgy;
        if (drag_tx != wx || drag_ty != wy) { drag_pend = 1; if (uptime_ms() - drag_ms >= 12) drag_apply(); }
    }
    mouse_show();
}
void gui_wheel(int d) {
    if (gui_on && d && !menu_open && app_focus >= 0 && apps[app_focus].used) { aev(app_focus, 4, d, 0, 0); return; }
    if (!gui_on || !menu_open || !d) return;
    int xx, yy, w, h, rv;
    menu_geom(&xx, &yy, &w, &h, &rv);
    int ns = mscroll + (d < 0 ? 1 : -1);
    if (ns < 0 || ns + rv > mcnt) return;
    mouse_hide(); mscroll = ns; menu_draw(); mouse_show();
}
void gui_mouse_abs(int x, int y, int btn) {
    if (!gui_on || !cells) return;
    gui_mouse(x - mx, y - my, btn);
}
int gui_enabled(void) { return gui_on; }
int gui_pending(void) { return gui_want && !gui_on && cells != NULL; }
void gui_hold_set(int on) { /* a Linux GUI program (X server) owns the screen: stop drawing; release = repaint */
    if (!gui_on) return;
    if (on) { gui_hold = 1; mouse_hide(); return; }
    if (gui_hold) { gui_hold = 0; gui_refresh(); }
}

/* ---- window API (syscalls 1030-1034) ---- */
int gui_win_create(int w, int h, const char *title, int owner, int flags) {
    if (!gui_on) return -19;
    int fs = flags & 1;                       /* bit 0: fullscreen, borderless, covers the taskbar */
    if (fs) { w = W; h = H; }
    if (w < 64 || h < 48) return -22;
    if (!fs && w > W - 40) w = W - 40;
    if (!fs && h > wa_y1() - wa_y0() - TITLE_H - 20) h = wa_y1() - wa_y0() - TITLE_H - 20;
    int i = -1;
    for (int k = 0; k < NAPP; k++) if (!apps[k].used) { i = k; break; }
    if (i < 0) return -24;
    u32 *b = kmalloc((u64)w * h * 4);
    if (!b) return -12;
    for (u64 k = 0; k < (u64)w * h; k++) b[k] = 0xf0f0f0;
    struct awin *a = &apps[i];
    memset(a, 0, sizeof *a);
    a->used = 1; a->owner = owner; a->w = w; a->h = h; a->buf = b; a->fs = fs;
    strncpy0(a->title, title, sizeof a->title);
    int n = 0; for (int k = 0; k < NAPP; k++) if (apps[k].used) n++;
    int x = (W - w - 2) / 2 + 24 * ((n - 1) % 5), y = wa_y0() + (wa_y1() - wa_y0() - h - TITLE_H - 1) / 2 + 24 * ((n - 1) % 5);
    if (x < 0) x = 0;
    if (y < wa_y0()) y = wa_y0();
    if (fs) { x = 0; y = 0; }
    a->x = x; a->y = y;
    order_raise(i); app_focus = i;
    mouse_hide();
    if (!fs) anim_rect(x + w / 2, y + h / 2, 8, 8, x, y, w + 2, h + TITLE_H + 1);
    desktop_draw();
    mouse_show();
    return i;
}
int gui_win_present(int i, u64 ubuf, int y0, int y1, int owner) {
    if (i < 0 || i >= NAPP || !apps[i].used || apps[i].owner != owner) return -22;
    struct awin *a = &apps[i];
    if (y0 < 0) y0 = 0;
    if (y1 > a->h) y1 = a->h;
    if (y1 <= y0) return 0;
    if (copy_from_user(a->buf + (u64)y0 * a->w, ubuf + (u64)y0 * a->w * 4, (u64)(y1 - y0) * a->w * 4)) return -14;
    if (a->min || gui_hold) return 0;
    mouse_hide();
    awin_blit(i, y0, y1);
    int p = 0; for (int k = 0; k < norder; k++) if (aorder[k] == i) p = k;
    for (int k = p + 1; k < norder; k++) awin_draw(aorder[k]);  /* windows above this one cover it again */
    if (menu_open) menu_draw();
    mouse_show();
    return 0;
}
int gui_win_event(int i, u64 uout, int owner) {
    if (i < 0 || i >= NAPP || !apps[i].used || apps[i].owner != owner) return -22;
    struct awin *a = &apps[i];
    if (a->qh == a->qt) return 0;
    struct gev e = a->q[a->qh]; a->qh = (a->qh + 1) % 64;
    if (copy_to_user(uout, &e, sizeof e)) return -14;
    return 1;
}
int gui_win_size(int i, int owner) { if (i < 0 || i >= NAPP || !apps[i].used || apps[i].owner != owner) return -22; return (apps[i].w << 16) | apps[i].h; }
void gui_win_close(int i) {
    if (i < 0 || i >= NAPP || !apps[i].used) return;
    kfree(apps[i].buf);
    apps[i].used = 0; apps[i].buf = NULL;
    order_remove(i);
    if (app_focus == i) app_focus = norder ? aorder[norder - 1] : -1;
    if (acap == i) acap = -1;
    if (adrag == i) adrag = -1;
    if (gui_on) { mouse_hide(); desktop_draw(); mouse_show(); caret(1); }
}
void gui_win_cleanup(int owner) { for (int k = 0; k < NAPP; k++) if (apps[k].used && apps[k].owner == owner) gui_win_close(k); }
int gui_key_hook(int c) { /* the focused app window gets the keyboard instead of the terminal */
    if (!gui_on || app_focus < 0 || !apps[app_focus].used || apps[app_focus].min) return 0;
    aev(app_focus, 2, c & 0xFF, 0, 0);
    return 1;
}

static u64 last_bar;
void gui_idle(void) {
    input_poll();
    if (!gui_on || !cells || gui_hold) return;
    if (drag_pend) drag_apply();
    u64 s = uptime_ms() / 1000;
    if (s != last_bar) {
        last_bar = s;
        if (fs_top() >= 0) return;          /* a fullscreen app owns the whole screen */
        mouse_hide();
        bar_draw();
        mouse_show();
    }
}
#else
void gui_idle(void) { input_poll(); }
#endif

#if TK_DESKTOP
/* ---- userland blit: copy w*h 0x00RRGGBB pixels to the screen ---- */
void gfx_blit(int x, int y, int w, int h, const u32 *src) {
    if (!fb) return;
    mouse_hide();
    for (int j = 0; j < h; j++) {
        if (y + j < 0 || y + j >= H) continue;
        for (int i = 0; i < w; i++) {
            if (x + i < 0 || x + i >= W) continue;
            fb[(u64)(y + j) * S + x + i] = cv(src[j * w + i]);
        }
    }
    mouse_show();
}
#endif
void gfx_info(u32 *w, u32 *h) { *w = (u32)W; *h = (u32)H; }

#if TK_DESKTOP
/* repaint everything (after a full-screen program drew over the desktop) */
void gui_refresh(void) {
    if (!cells) return;
    mshown = 0;
    desktop_draw();
    dlo = rows; dhi = -1;
    caret(1);
    mouse_show();
}
#endif
