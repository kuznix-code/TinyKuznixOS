/* TinyKuznixOS - /dev/fb0 (Linux fbdev ioctls + mmap of the framebuffer) and /dev/input/event0 (evdev: PS/2 keyboard + every
 * pointing device) so X servers (xf86-video-fbdev + xf86-input-evdev) and other Linux GUI programs can run in Alpine editions.
 * While a program has event0 open the keyboard goes to it exclusively (not to the terminal); opening the framebuffer in graphics
 * mode (KDSETMODE KD_GRAPHICS) makes the desktop stop drawing. USB keyboards are not delivered as key events yet. */
#include "../tk.h"

/* ---- framebuffer ---- */
s64 fb_ioctl(u64 req, u64 arg) {
    u32 w, h; gfx_info(&w, &h);
    u32 stride = g_bi->fb_stride * 4;
    switch (req) {
    case 0x4600: case 0x4601: { /* FBIOGET_VSCREENINFO / FBIOPUT_VSCREENINFO (the mode cannot change; PUT just reports it back) */
        u32 v[40]; memset(v, 0, sizeof v);
        v[0] = w; v[1] = h; v[2] = w; v[3] = h; v[6] = 32;
        int bgr = g_bi->fb_bgr;                  /* 1: pixel = 0x00RRGGBB (red at bit 16) */
        v[8] = bgr ? 16 : 0; v[9] = 8; v[11] = 8; v[12] = 8; v[14] = bgr ? 0 : 16; v[15] = 8;
        v[22] = 0xFFFFFFFF; v[23] = 0xFFFFFFFF;
        return copy_to_user(arg, v, 160);
    }
    case 0x4602: { /* FBIOGET_FSCREENINFO */
        u8 b[80]; memset(b, 0, sizeof b);
        memcpy(b, "TinyKuznix fb", 13);
        u64 ph = g_bi->fb_base; memcpy(b + 16, &ph, 8);
        u32 len = stride * h; memcpy(b + 24, &len, 4);
        u32 vis = 2; memcpy(b + 36, &vis, 4);         /* FB_VISUAL_TRUECOLOR, type 0 = packed pixels */
        memcpy(b + 48, &stride, 4);
        return copy_to_user(arg, b, 80);
    }
    case 0x4606: case 0x4611: case 0x4605: return 0;  /* PAN_DISPLAY, BLANK, GET/PUT_CON2FBMAP */
    }
    return -ENOTTY;
}
u64 fb_phys(void) { return g_bi->fb_base; }
u64 fb_bytes(void) { u32 w, h; gfx_info(&w, &h); return (u64)g_bi->fb_stride * 4 * h; }

/* ---- evdev ---- */
struct ie { u64 sec, usec; u16 type, code; s32 value; };
#define EVN 256
static struct ie ring[EVN];
static u32 head, tail;
static int opens;
int evdev_grabbed(void) { return opens > 0; }
void evdev_open(void) { if (!opens++) head = tail = 0; }
void evdev_close(void) { if (opens > 0) opens--; }
static void push(u16 t, u16 c, s32 v) {
    if (!opens || head - tail >= EVN) return;
    u64 us = uptime_us();
    ring[head++ % EVN] = (struct ie){us / 1000000, us % 1000000, t, c, v};
}
static void syn(void) { push(0, 0, 0); wake_chan(&io_event); }
/* PS/2 set-1 make/break: the make codes up to 0x58 equal Linux KEY_* codes; extended (E0) keys are mapped below */
void evdev_key(u8 sc, int ext, int release) {
    int code = sc;
    if (ext) {
        switch (sc) {
        case 0x48: code = 103; break; case 0x50: code = 108; break; case 0x4B: code = 105; break; case 0x4D: code = 106; break; /* arrows */
        case 0x47: code = 102; break; case 0x4F: code = 107; break; case 0x49: code = 104; break; case 0x51: code = 109; break; /* home end pgup pgdn */
        case 0x52: code = 110; break; case 0x53: code = 111; break; case 0x1C: code = 96; break; case 0x1D: code = 97; break;     /* ins del kpenter rctrl */
        case 0x38: code = 100; break; case 0x35: code = 98; break; case 0x5B: code = 125; break; case 0x5C: code = 126; break; case 0x5D: code = 127; break;
        default: return;
        }
    }
    push(1, (u16)code, release ? 0 : 1);
    syn();
}
void evdev_ptr(int dx, int dy, int wheel, int buttons) {
    static int pb;
    if (!opens) return;
    if (dx) push(2, 0, dx);
    if (dy) push(2, 1, dy);
    if (wheel) push(2, 8, wheel < 0 ? -1 : 1);
    for (int i = 0; i < 3; i++) if (((buttons ^ pb) >> i) & 1) push(1, (u16)(0x110 + (i == 1 ? 1 : i == 2 ? 2 : 0) * 0 + (i == 0 ? 0 : i == 1 ? 1 : 2)), (buttons >> i) & 1);
    pb = buttons;
    syn();
}
s64 evdev_read(struct file *f, void *buf, u64 n) {
    n /= sizeof(struct ie);
    if (!n) return -EINVAL;
    while (head == tail) {
        if (f->flags & O_NONBLOCK) return -EAGAIN;
        if (signal_pending(current)) return -ERESTARTSYS;
        sleep_on(&io_event);
    }
    u64 k = 0;
    while (k < n && head != tail) { ((struct ie *)buf)[k++] = ring[tail++ % EVN]; }
    return (s64)(k * sizeof(struct ie));
}
int evdev_poll(void) { return head != tail ? 1 : 0; }
static void setbit(u8 *b, u64 len, int bit) { if ((u64)(bit / 8) < len) b[bit / 8] |= (u8)(1 << (bit % 8)); }
s64 evdev_ioctl(u64 req, u64 arg) {
    if (((req >> 8) & 0xFF) != 'E') return -ENOTTY;
    u32 nr = (u32)req & 0xFF, sz = (u32)(req >> 16) & 0x3FFF;
    u8 out[128]; memset(out, 0, sizeof out);
    if (sz > sizeof out) sz = sizeof out;
    if (nr == 0x01) { u32 v = 0x010001; memcpy(out, &v, 4); sz = 4; }                          /* EVIOCGVERSION */
    else if (nr == 0x02) { u16 id[4] = {0x11, 1, 1, 1}; memcpy(out, id, 8); sz = 8; }          /* EVIOCGID */
    else if (nr == 0x06) { const char *s = "TinyKuznixOS keyboard+mouse"; memcpy(out, s, strlen(s) + 1); sz = (u32)strlen(s) + 1; } /* EVIOCGNAME */
    else if (nr == 0x09) { sz = sz > 4 ? 4 : sz; }                                              /* EVIOCGPROP */
    else if (nr == 0x20) { setbit(out, sz, 0); setbit(out, sz, 1); setbit(out, sz, 2); }        /* EVIOCGBIT(0): SYN KEY REL */
    else if (nr == 0x21) { for (int k = 1; k < 128; k++) setbit(out, sz, k); for (int k = 0x110; k < 0x113; k++) setbit(out, sz, k); } /* KEY bits */
    else if (nr == 0x22) { setbit(out, sz, 0); setbit(out, sz, 1); setbit(out, sz, 8); }        /* REL_X REL_Y REL_WHEEL */
    else if (nr >= 0x18 && nr <= 0x1B) { }                                                      /* EVIOCGKEY/LED/SND/SW: all clear */
    else if (nr == 0x90 || nr == 0x03 || nr == 0x04 || nr == 0x80) return 0;                    /* GRAB, GKEYCODE, ... */
    else if (nr >= 0x20 && nr < 0x40) { }                                                       /* other EVIOCGBIT/ABS: empty */
    else return -ENOTTY;
    if (((req >> 30) & 3) == 2) return copy_to_user(arg, out, sz);
    return 0;
}
