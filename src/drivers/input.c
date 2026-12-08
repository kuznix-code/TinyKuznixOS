/* TinyKuznixOS - PS/2 keyboard + mouse (polled; scancode set 1) */
#include "../tk.h"

static const char km[] = "\0\x1b" "1234567890-=\b\tqwertyuiop[]\n\0asdfghjkl;'`\0\\zxcvbnm,./\0*\0 ";
static const char ks[] = "\0\x1b" "!@#$%^&*()_+\b\tQWERTYUIOP{}\n\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0*\0 ";

static int shift, ctrl, caps, ext;
static u8 q[128];
static unsigned qh, qt;

static void push(int c) {
    if (qt - qh < sizeof q) q[qt++ % sizeof q] = (u8)c;
}
static void pushs(const char *s) {
    while (*s) push(*s++);
}

int kbd_getc(void) {
    if (qh == qt) return -1;
    return q[qh++ % sizeof q];
}

static void key(u8 sc) {
    if (sc == 0xE0) { ext = 1; return; }
    int rel = sc & 0x80;
    sc &= 0x7F;
    int e = ext;
    ext = 0;
    if (sc == 0x2A || sc == 0x36) { shift = !rel; return; }
    if (sc == 0x1D) { ctrl = !rel; return; }
    if (sc == 0x3A) { if (!rel) caps = !caps; return; }
    if (rel) return;
    if (e) {
        switch (sc) {
        case 0x48: pushs("\x1b[A"); break;
        case 0x50: pushs("\x1b[B"); break;
        case 0x4D: pushs("\x1b[C"); break;
        case 0x4B: pushs("\x1b[D"); break;
        case 0x47: pushs("\x1b[H"); break;
        case 0x4F: pushs("\x1b[F"); break;
        case 0x53: push(0x7F); break;
        case 0x35: push('/'); break;
        case 0x1C: push('\n'); break;
        }
        return;
    }
    if (sc >= sizeof km - 1) return;
    char c = shift ? ks[sc] : km[sc];
    if (!c) return;
    if (caps && c >= 'a' && c <= 'z' && !shift) c -= 32;
    else if (caps && c >= 'A' && c <= 'Z' && shift) c += 32;
    if (ctrl && c >= 'a' && c <= 'z') c -= 96;
    else if (ctrl && c >= 'A' && c <= 'Z') c -= 64;
    push(c);
}

static u8 mp[3];
static int mi;
static int mbtn;
static void mouse(u8 b) {
    if (mi == 0 && !(b & 8)) return; /* resync */
    mp[mi++] = b;
    if (mi < 3) return;
    mi = 0;
    int dx = mp[1] - ((mp[0] << 4) & 0x100);
    int dy = mp[2] - ((mp[0] << 3) & 0x100);
    mbtn = mp[0] & 7;
    gui_mouse(dx, -dy, mbtn);
}

void input_poll(void) {
    for (int n = 0; n < 64; n++) {
        u8 s = inb(0x64);
        if (!(s & 1)) break;
        u8 d = inb(0x60);
        if (s & 0x20) mouse(d);
        else key(d);
    }
}

static int wait_in(void) {
    for (int i = 0; i < 100000; i++) if (!(inb(0x64) & 2)) return 1;
    return 0;
}
static int wait_out(void) {
    for (int i = 0; i < 100000; i++) if (inb(0x64) & 1) return 1;
    return 0;
}
static void kc(u8 c) { if (wait_in()) outb(0x64, c); }
static void kd(u8 c) { if (wait_in()) outb(0x60, c); }

void input_init(void) {
    while (inb(0x64) & 1) inb(0x60);
    kc(0xA8); /* enable aux port */
    kc(0x20);
    u8 cfg = wait_out() ? inb(0x60) : 0x45;
    cfg = (cfg | 0x40) & ~0x23; /* translation on, IRQs off (we poll), aux clock on */
    kc(0x60); kd(cfg);
    kc(0xD4); kd(0xF6); if (wait_out()) inb(0x60);
    kc(0xD4); kd(0xF4); if (wait_out()) inb(0x60);
    while (inb(0x64) & 1) inb(0x60);
}
