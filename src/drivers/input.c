/* TinyKuznixOS - PS/2 keyboard + mouse/touchpad (polled; scancode set 1 via controller translation), serial console */
#include "../tk.h"

static const char km[] = "\0\x1b" "1234567890-=\b\tqwertyuiop[]\n\0asdfghjkl;'`\0\\zxcvbnm,./\0*\0 ";
static const char ks[] = "\0\x1b" "!@#$%^&*()_+\b\tQWERTYUIOP{}\n\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0*\0 ";

static int shift, ctrl, alt, caps, ext;
static int mouse_pkt = 3;
static int ps2_aux_ok;

static void pushs(const char *s) {
    while (*s) kbd_push_key((u8)*s++);
}

static void key(u8 sc) {
    if (sc == 0xE0) { ext = 1; return; }
    if (sc == 0xE1) { ext = 2; return; }
    int rel = sc & 0x80;
    sc &= 0x7F;
    int e = ext;
    if (evdev_grabbed() && e != 2) { evdev_key(sc, e, rel); ext = 0; return; } /* a Linux GUI program (X) owns the keyboard */
    if (e == 2) { if (sc == 0x45 || rel) ext = 0; return; } /* Pause sequence: swallow */
    ext = 0;
    if (sc == 0x2A || sc == 0x36) { if (!e) shift = !rel; return; }
    if (sc == 0x1D) { ctrl = !rel; return; }
    if (sc == 0x38) { alt = !rel; return; }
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
        case 0x49: pushs("\x1b[5~"); break;
        case 0x51: pushs("\x1b[6~"); break;
        case 0x52: pushs("\x1b[2~"); break;
        case 0x53: pushs("\x1b[3~"); break;
        case 0x35: kbd_push_key('/'); break;
        case 0x1C: kbd_push_key('\n'); break;
        }
        return;
    }
    static const char *fk[] = {"\x1bOP", "\x1bOQ", "\x1bOR", "\x1bOS", "\x1b[15~", "\x1b[17~", "\x1b[18~", "\x1b[19~",
                               "\x1b[20~", "\x1b[21~"};
    if (sc >= 0x3B && sc <= 0x44) { pushs(fk[sc - 0x3B]); return; }
    if (sc == 0x57) { pushs("\x1b[23~"); return; }
    if (sc == 0x58) { pushs("\x1b[24~"); return; }
    if (sc >= sizeof km - 1) return;
    char c = shift ? ks[sc] : km[sc];
    if (!c) return;
    if (caps && c >= 'a' && c <= 'z') c -= 32;
    else if (caps && c >= 'A' && c <= 'Z') c += 32;
    if (ctrl) {
        if (c >= 'a' && c <= 'z') c -= 96;
        else if (c >= 'A' && c <= 'Z') c -= 64;
        else if (c == '[') c = 27;
        else if (c == '\\') c = 28;
        else if (c == ']') c = 29;
        else if (c == ' ') c = 0;
    }
    if (alt) kbd_push_key(0x1b);
    kbd_push_key((u8)c);
}

static u8 mp[4];
static int mi;
static void mouse(u8 b) {
    if (mi == 0 && !(b & 8)) return; /* resync on the always-set bit 3 of byte 0 */
    mp[mi++] = b;
    if (mi < mouse_pkt) return;
    mi = 0;
    int dx = mp[1] - ((mp[0] << 4) & 0x100);
    int dy = mp[2] - ((mp[0] << 3) & 0x100);
    int wheel = 0;
    if (mouse_pkt == 4) {
        wheel = mp[3] & 0xF;
        if (wheel & 8) wheel -= 16;
    }
    ptr_event(dx, -dy, wheel, mp[0] & 7);
}

static int no_ps2; /* 0xFF on the status port = no i8042 at all (modern laptops, USB-only PCs) */
void input_poll(void) {
    if (no_ps2) return;
    for (int n = 0; n < 64; n++) {
        u8 s = inb(0x64);
        if (!(s & 1)) break;
        u8 d = inb(0x60);
        if (s & 0x20) mouse(d);
        else key(d);
    }
}

void poll_devices(void) {
    input_poll();
    usb_poll();
    i2c_hid_poll();
    net_poll();
    hda_poll();
    for (int n = 0; n < 32; n++) {
        int c = serial_getc();
        if (c < 0) break;
        tty_input(c);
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
static int aux_cmd(u8 c) { /* returns the response byte (0xFA = ACK) or -1 */
    kc(0xD4); kd(c);
    if (!wait_out()) return -1;
    return inb(0x60);
}

void input_init(void) {
    if (inb(0x64) == 0xFF) { no_ps2 = 1; return; }
    for (int i = 0; i < 64 && (inb(0x64) & 1); i++) inb(0x60);
    kc(0xA8); /* enable aux port */
    kc(0x20);
    u8 cfg = wait_out() ? inb(0x60) : 0x45;
    cfg = (cfg | 0x40) & ~0x23; /* translation on, IRQs off (we poll), clocks on */
    kc(0x60); kd(cfg);
    if (aux_cmd(0xF6) == 0xFA) {        /* set defaults */
        ps2_aux_ok = 1;
        /* IntelliMouse magic knock: sample rate 200, 100, 80 enables the wheel byte; most touchpads emulate it */
        aux_cmd(0xF3); aux_cmd(200);
        aux_cmd(0xF3); aux_cmd(100);
        aux_cmd(0xF3); aux_cmd(80);
        if (aux_cmd(0xF2) == 0xFA && wait_out() && inb(0x60) == 3) mouse_pkt = 4;
        aux_cmd(0xF3); aux_cmd(100); /* sample rate */
        aux_cmd(0xE8); aux_cmd(3);   /* resolution: 8 counts/mm */
        aux_cmd(0xF4);               /* enable streaming */
    }
    for (int i = 0; i < 64 && (inb(0x64) & 1); i++) inb(0x60);
    (void)ps2_aux_ok;
}

/* relative pointer from any driver */
void ptr_event(int dx, int dy, int wheel, int buttons) {
    evdev_ptr(dx, dy, wheel, buttons);
    gui_mouse(dx, dy, buttons);
    if (wheel) gui_wheel(wheel);
}
void ptr_abs_event(int x, int y, int maxx, int maxy, int buttons) {
    u32 w, h;
    gfx_info(&w, &h);
    if (maxx <= 0 || maxy <= 0) return;
    gui_mouse_abs((int)((long long)x * (long long)(w - 1) / maxx), (int)((long long)y * (long long)(h - 1) / maxy), buttons);
}

int input_has_ps2(void) { return !no_ps2; }
