/* TinyKuznixOS - framebuffer console + minimal desktop (top bar, draggable terminal window, mouse cursor) */
#include "../tk.h"
#include "../core/font_data.h"

static u32 *fb;
static int W, H, S, swap, gui_on;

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
#define C_DESK 0x1d3b53
#define C_BAR 0x0f1d29
#define C_TITLE 0x2e6f9e
#define C_FRAME 0x0a141c

/* ---- terminal state ---- */
static int cols, rows, cx, cy, ox, oy; /* content origin in pixels */
static u16 *cells;
static int fgc = 7, bgc = 0, esc_state, esc_n, esc_p[4], caret_on;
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

static void cell_draw(int c, int r) {
    u16 v = cells[r * cols + c];
    glyph(ox + c * 8, oy + r * 16, v & 0xFF, pal[(v >> 8) & 15], pal[(v >> 12) & 15]);
}
static void caret(int on) {
    if (!cells) return;
    u16 v = cells[cy * cols + cx];
    if (!on) { cell_draw(cx, cy); return; }
    glyph(ox + cx * 8, oy + cy * 16, v & 0xFF, pal[(v >> 12) & 15], pal[(v >> 8) & 15]);
}
static void cells_draw_all(void) {
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++) cell_draw(c, r);
}

static void bar_draw(void) {
    if (!gui_on) return;
    rect(0, 0, W, 24, C_BAR);
    text(10, 4, TK_NAME " " TK_VERSION, 0xffffff, C_BAR);
    char b[64];
    u64 s = uptime_ms() / 1000;
    ksnprintf(b, sizeof b, "up %02d:%02d  mem %d/%d MB", (int)(s / 60 % 100), (int)(s % 60),
              (int)((mm_total_pages() - mm_free_pages()) / 256), (int)(mm_total_pages() / 256));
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
    if (gui_on) rect(0, 0, W, H, C_DESK);
    bar_draw();
    window_draw();
}

static void place_window(int nx, int ny) {
    wx = nx; wy = ny;
    ox = wx + 5; oy = wy + 26;
}

void gui_init(struct bootinfo *bi, int gui) {
    fb = (u32 *)bi->fb_base; W = bi->fb_w; H = bi->fb_h; S = bi->fb_stride;
    swap = !bi->fb_bgr;
    if (!fb || !W) { cells = NULL; return; }
    gui_on = gui;
    if (gui) {
        cols = (W - 40) / 8; if (cols > 80) cols = 80;
        rows = (H - 24 - 60) / 16; if (rows > 30) rows = 30;
        ww = cols * 8 + 10; wh = rows * 16 + 31;
        place_window((W - ww) / 2, 24 + (H - 24 - wh) / 2);
        mx = W / 2; my = H / 2;
    } else {
        cols = W / 8; rows = H / 16; ox = oy = 0;
    }
    cells = page_alloc();
    /* cells need cols*rows*2 bytes: up to 4800 B for gui; full-screen mode may need more -> take extra pages */
    u64 need = (u64)cols * rows * 2;
    if (need > 4096) {
        u8 *first = (u8 *)cells;
        u64 n = (need + 4095) / 4096;
        /* frames come from a LIFO list built in ascending order, so consecutive allocs are adjacent */
        for (u64 i = 1; i < n; i++) {
            u8 *p = page_alloc();
            if (p != first + i * 4096) { cells = NULL; return; }
        }
    }
    for (int i = 0; i < cols * rows; i++) cells[i] = ' ' | (7 << 8);
    desktop_draw();
    caret(1); caret_on = 1;
    mouse_show();
}

static void scroll(void) {
    memmove(cells, cells + cols, (u64)cols * (rows - 1) * 2);
    for (int c = 0; c < cols; c++) cells[(rows - 1) * cols + c] = ' ' | (fgc << 8) | (bgc << 12);
    for (int y = 0; y < (rows - 1) * 16; y++)
        memcpy(fb + (u64)(oy + y) * S + ox, fb + (u64)(oy + y + 16) * S + ox, (u64)cols * 8 * 4);
    for (int c = 0; c < cols; c++) cell_draw(c, rows - 1);
}

static void put(int c) {
    if (c == '\n') { cx = 0; if (++cy >= rows) { cy = rows - 1; scroll(); } return; }
    if (c == '\r') { cx = 0; return; }
    if (c == '\b') { if (cx > 0) cx--; return; }
    if (c == '\t') { cx = (cx + 8) & ~7; if (cx >= cols) cx = cols - 1; return; }
    if (c < 32 || c > 126) return;
    if (cx >= cols) { cx = 0; if (++cy >= rows) { cy = rows - 1; scroll(); } }
    cells[cy * cols + cx] = (u16)(c | (fgc << 8) | (bgc << 12));
    cell_draw(cx, cy);
    cx++;
}

static void csi(int fin) {
    int a = esc_p[0], b = esc_p[1];
    switch (fin) {
    case 'm':
        for (int i = 0; i < (esc_n ? esc_n : 1); i++) {
            int p = esc_p[i];
            if (p == 0) fgc = 7, bgc = 0;
            else if (p >= 30 && p <= 37) fgc = p - 30;
            else if (p >= 90 && p <= 97) fgc = p - 90 + 8;
            else if (p >= 40 && p <= 47) bgc = p - 40;
            else if (p == 39) fgc = 7;
            else if (p == 49) bgc = 0;
            else if (p == 1 && fgc < 8) fgc += 8;
        }
        break;
    case 'H': case 'f':
        cy = (a ? a : 1) - 1; cx = (b ? b : 1) - 1;
        if (cy >= rows) cy = rows - 1;
        if (cx >= cols) cx = cols - 1;
        break;
    case 'A': cy -= a ? a : 1; if (cy < 0) cy = 0; break;
    case 'B': cy += a ? a : 1; if (cy >= rows) cy = rows - 1; break;
    case 'C': cx += a ? a : 1; if (cx >= cols) cx = cols - 1; break;
    case 'D': cx -= a ? a : 1; if (cx < 0) cx = 0; break;
    case 'J':
        if (a == 2 || a == 3) {
            for (int i = 0; i < cols * rows; i++) cells[i] = ' ' | (7 << 8);
            cells_draw_all();
        }
        break;
    case 'K':
        for (int c = (a == 1 ? 0 : cx); c < (a == 1 ? cx + 1 : cols); c++) {
            cells[cy * cols + c] = ' ' | (fgc << 8) | (bgc << 12);
            cell_draw(c, cy);
        }
        break;
    }
}

void term_write(const char *s, int n) {
    if (!cells) return;
    mouse_hide();
    caret(0);
    for (int i = 0; i < n; i++) {
        u8 ch = (u8)s[i];
        if (esc_state == 0) {
            if (ch == 0x1b) esc_state = 1;
            else put(ch);
        } else if (esc_state == 1) {
            if (ch == '[') { esc_state = 2; esc_n = 0; esc_p[0] = esc_p[1] = esc_p[2] = esc_p[3] = 0; }
            else esc_state = 0;
        } else {
            if (ch >= '0' && ch <= '9') { if (esc_n == 0) esc_n = 1; esc_p[esc_n - 1] = esc_p[esc_n - 1] * 10 + ch - '0'; }
            else if (ch == ';') { if (esc_n < 4) esc_n++; if (esc_n == 1) esc_n = 2; }
            else if (ch == '?') { }
            else { csi(ch); esc_state = 0; }
        }
    }
    caret(1);
    mouse_show();
}

void term_size(int *c, int *r) { *c = cols; *r = rows; }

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
            rect(wx, wy, ww, wh, C_DESK);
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
void gfx_info(u32 *w, u32 *h) { *w = (u32)W; *h = (u32)H; }

/* repaint everything (after a full-screen program drew over the desktop) */
void gui_refresh(void) {
    if (!cells) return;
    mshown = 0;
    desktop_draw();
    caret(1);
    mouse_show();
}
