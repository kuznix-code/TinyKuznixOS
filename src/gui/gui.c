/* TinyKuznixOS - framebuffer console; with TK_DESKTOP=1 also a minimal desktop (top bar, draggable terminal window,
 * mouse cursor). Server builds compile with TK_DESKTOP=0 and contain none of the desktop code. */
#include "../tk.h"
#include "../core/font_data.h"

static u32 *fb;
static int W, H, S, swap;
#if TK_DESKTOP
static int gui_on;
#endif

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
#if TK_DESKTOP
#define C_DESK 0x1d3b53
#define C_FRAME 0x0a141c
#if TK_DESKTOP
/* themes: 0 = default, 1 = BFDI (bright, cartoon-ish) */
static int theme;
static u32 C_BAR_v(void) { return theme ? 0x1565c0 : 0x0f1d29; }
static u32 C_TITLE_v(void) { return theme ? 0xfb8c00 : 0x2e6f9e; }
#define C_BAR C_BAR_v()
#define C_TITLE C_TITLE_v()
#define C_DESKBG (theme ? 0x4fc3f7 : C_DESK)
/* wallpaper: w*h 0x00RRGGBB pixels, scaled to cover the screen (aspect ratio kept, centre-cropped), nearest-neighbour, while painting */
static u32 *wall;
static int ww_, wh_;
static void desk_rect(int x, int y, int w, int h) {
    if (!wall) { rect(x, y, w, h, C_DESKBG); return; }
    if (x < 0) w += x, x = 0;
    if (y < 0) h += y, y = 0;
    if (x + w > W) w = W - x;
    if (y + h > H) h = H - y;
    u64 vw = ww_, vh = wh_, ox = 0, oy = 0;
    if ((u64)W * wh_ > (u64)H * ww_) { vh = (u64)H * ww_ / W; oy = (wh_ - vh) / 2; }
    else { vw = (u64)W * wh_ / H; ox = (ww_ - vw) / 2; }
    for (int j = 0; j < h; j++) {
        u32 *p = fb + (u64)(y + j) * S + x;
        const u32 *row = wall + (oy + (u64)(y + j) * vh / H) * ww_ + ox;
        for (int i = 0; i < w; i++) p[i] = cv(row[(u64)(x + i) * vw / W]);
    }
}
int gfx_set_wallpaper(int w, int h, const u32 *px) {
    if (w == 0) { u32 *o = wall; wall = NULL; if (o) kfree(o); return 0; }
    if (w < 16 || h < 16 || w > 1920 || h > 1080) return -22;
    u32 *n = kmalloc((u64)w * h * 4);
    if (!n) return -12;
    for (u64 i = 0; i < (u64)w * h; i++) n[i] = px[i];
    u32 *o = wall; wall = n; ww_ = w; wh_ = h;
    if (o) kfree(o);
    return 0;
}
int gfx_set_theme(int t) { theme = (t && CONFIG_DESK_BFDI_THEME) ? 1 : 0; return 0; }
#endif
#endif

/* ---- terminal state ---- */
static int cols, rows, cx, cy, ox, oy; /* content origin in pixels */
static u16 *cells;
static u64 cells_cap;                  /* capacity of `cells` in entries */
#if TK_DESKTOP
static int gui_want;                   /* mode=desktop requested: the desktop comes up after boot (gui_start) */
#endif
/* escape-sequence parser + attributes */
static int fgc = 7, bgc = 0, bold, rev, caret_on, cursor_vis = 1;
static int esc_state, esc_np, esc_priv, esc_inter, esc_p[16], esc_str;
static int rtop, rbot;                 /* scroll region (inclusive rows) */
static int svx, svy, g0_gfx, utf_left, utf_cp;
#if TK_DESKTOP
static int wx, wy, ww, wh;
static int mx, my, mshown, drag, dgx, dgy, pbtn;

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
    if (!gui_on || mshown) return;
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
#else
#define mouse_hide() ((void)0)
#define mouse_show() ((void)0)
#endif

static void cell_draw(int c, int r) {
    u16 v = cells[r * cols + c];
    glyph(ox + c * 8, oy + r * 16, v & 0xFF, pal[(v >> 8) & 15], pal[(v >> 12) & 15]);
}
static void caret(int on) {
    if (!cells) return;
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
static void bar_draw(void) {
    if (!gui_on) return;
    rect(0, 0, W, 24, C_BAR);
    text(10, 4, TK_NAME " " TK_VERSION, 0xffffff, C_BAR);
    char b[64];
    u64 s = uptime_ms() / 1000;
    u64 mt = mem_total_bytes() >> 20, mf = mem_free_bytes() >> 20;
    ksnprintf(b, sizeof b, "up %02d:%02d  RAM %d used / %d MB (%d free)", (int)(s / 60 % 100), (int)(s % 60),
              (int)(mt - mf), (int)mt, (int)mf);
    text(W - 10 - (int)strlen(b) * 8, 4, b, 0xa8c8e0, C_BAR);
}

static void window_draw(void) {
    if (!gui_on) { cells_draw_all(); return; }
    rect(wx, wy, ww, wh, C_FRAME);
    rect(wx + 1, wy + 1, ww - 2, 20, C_TITLE);
    text(wx + 10, wy + 3, "tksh - " TK_NAME, 0xffffff, C_TITLE);
    rect(wx + ww - 20, wy + 6, 10, 10, 0xd05050);
    rect(wx + ww - 36, wy + 6, 10, 10, 0xd0b050);
    rect(wx + 1, wy + 22, ww - 2, wh - 23, pal[0]);
    cells_draw_all();
}

static void desktop_draw(void) {
    if (gui_on) desk_rect(0, 0, W, H);
    bar_draw();
    window_draw();
}

static void place_window(int nx, int ny) {
    wx = nx; wy = ny;
    ox = wx + 5; oy = wy + 26;
}
#else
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
    rows = (H - 24 - 60) / 16; if (rows > 30) rows = 30;
    ww = cols * 8 + 10; wh = rows * 16 + 31;
    place_window((W - ww) / 2, 24 + (H - 24 - wh) / 2);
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
    u64 need = (u64)cols * rows * 2;
    if (need < 80 * 30 * 2) need = 80 * 30 * 2;
    cells = page_alloc_contig((need + 4095) / 4096);
    if (!cells) return;
    cells_cap = need / 2;
    term_reset();
    for (int i = 0; i < cols * rows; i++) cells[i] = ' ' | (7 << 8);
    rect(0, 0, W, H, pal[0]);
    desktop_draw();
    caret(1); caret_on = 1;
}

#if TK_DESKTOP
void gui_start(void) {
    if (!gui_want || gui_on || !cells) return;
    mouse_hide();
    gui_on = 1;
    geometry_desktop();
    term_reset();
    for (int i = 0; i < cols * rows; i++) cells[i] = ' ' | (7 << 8);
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
    for (int c = c0; c < c1; c++) { cells[r * cols + c] = blank(); cell_draw(c, r); }
}
static void row_redraw(int r) { for (int c = 0; c < cols; c++) cell_draw(c, r); }

/* scroll rows [t, b] up by n lines (n > 0) or down (n < 0) */
static void region_scroll(int t, int b, int n) {
    int h = b - t + 1;
    if (h <= 0 || n == 0) return;
    int k = n > 0 ? n : -n;
    if (k > h) k = h;
    if (k < h) {
        if (n > 0) memmove(cells + t * cols, cells + (t + k) * cols, (u64)cols * (h - k) * 2);
        else memmove(cells + (t + k) * cols, cells + t * cols, (u64)cols * (h - k) * 2);
        int src = n > 0 ? t + k : t, dst = n > 0 ? t : t + k;
        int lines = (h - k) * 16;
        if (n > 0) {
            for (int y = 0; y < lines; y++)
                memcpy(fb + (u64)(oy + dst * 16 + y) * S + ox, fb + (u64)(oy + src * 16 + y) * S + ox, (u64)cols * 8 * 4);
        } else {
            for (int y = lines - 1; y >= 0; y--)
                memcpy(fb + (u64)(oy + dst * 16 + y) * S + ox, fb + (u64)(oy + src * 16 + y) * S + ox, (u64)cols * 8 * 4);
        }
    }
    int c0 = n > 0 ? b - k + 1 : t, c1 = n > 0 ? b + 1 : t + k;
    for (int r = c0; r < c1; r++) row_clear(r, 0, cols);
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
    cell_draw(cx, cy);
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
void gui_mouse(int dx, int dy, int btn) {
    if (!gui_on || !cells) return;
    int nmx = mx + dx, nmy = my + dy;
    if (nmx < 0) nmx = 0;
    if (nmy < 0) nmy = 0;
    if (nmx > W - 1) nmx = W - 1;
    if (nmy > H - 1) nmy = H - 1;
    int down = (btn & 1) && !(pbtn & 1);
    pbtn = btn;
    mouse_hide();
    mx = nmx; my = nmy;
    if (down && mx >= wx && mx < wx + ww && my >= wy && my < wy + 22) drag = 1, dgx = mx - wx, dgy = my - wy;
    if (!(btn & 1)) drag = 0;
    if (drag) {
        int nx = mx - dgx, ny = my - dgy;
        if (ny < 24) ny = 24;
        if (nx != wx || ny != wy) {
            desk_rect(wx, wy, ww, wh);
            place_window(nx, ny);
            window_draw();
            caret(1);
        }
    }
    mouse_show();
}

void gui_mouse_abs(int x, int y, int btn) {
    if (!gui_on || !cells) return;
    gui_mouse(x - mx, y - my, btn);
}
int gui_enabled(void) { return gui_on; }
int gui_pending(void) { return gui_want && !gui_on && cells != NULL; }

static u64 last_bar;
void gui_idle(void) {
    input_poll();
    if (!gui_on || !cells) return;
    u64 s = uptime_ms() / 1000;
    if (s != last_bar) {
        last_bar = s;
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
    caret(1);
    mouse_show();
}
#endif
