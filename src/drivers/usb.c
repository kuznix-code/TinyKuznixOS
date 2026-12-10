/* TinyKuznixOS - xHCI (USB 3/2/1) host controller driver, polled, HID only.
 *
 * Supports keyboards and mice via the HID boot protocol and any other HID pointing device (USB tablets, touch
 * screens, mice with report descriptors) through a small report-descriptor parser. Devices must be plugged into a
 * root port (external hubs are not supported yet). Everything is polled from usb_poll(), no interrupts are used.
 * PS/2 / touchpad support lives in input.c; I2C-HID touchpads are not supported.
 */
#include "../tk.h"

#define PAGE_SZ 4096
#define RING_N 256

static volatile u8 *cap, *op, *rt;
static volatile u32 *db;
static int maxslots, maxports, ctxsz, ac64, nports_found;
static u64 *dcbaa;

struct ring { volatile u32 *trb; int enq, cycle; };
static struct ring cmdr;
static volatile u32 *evr;
static int evdeq, evcyc;
static int port_change;

static u32 rd32(volatile u8 *b, u32 o) { return *(volatile u32 *)(b + o); }
static void wr32(volatile u8 *b, u32 o, u32 v) { *(volatile u32 *)(b + o) = v; }
static void wr64(volatile u8 *b, u32 o, u64 v) { wr32(b, o, (u32)v); wr32(b, o + 4, (u32)(v >> 32)); }
static void udelay(u64 us) { u64 t = uptime_us() + us; while (uptime_us() < t) __asm__ volatile("pause"); }
static void mdelay(u64 ms) { udelay(ms * 1000); }
static u64 pa(void *p) { return (u64)p; } /* the kernel is identity mapped */

/* ---------------- rings ---------------- */
static void ring_init(struct ring *r) {
    r->trb = page_alloc();
    r->enq = 0;
    r->cycle = 1;
    volatile u32 *l = r->trb + (RING_N - 1) * 4;
    l[0] = (u32)pa((void *)r->trb); l[1] = (u32)(pa((void *)r->trb) >> 32); l[2] = 0;
    l[3] = (6u << 10) | 2; /* link, toggle cycle; cycle bit set when handed over */
}
static u64 ring_push(struct ring *r, u32 p0, u32 p1, u32 st, u32 ctl) {
    volatile u32 *t = r->trb + r->enq * 4;
    t[0] = p0; t[1] = p1; t[2] = st;
    __asm__ volatile("" ::: "memory");
    t[3] = (ctl & ~1u) | (u32)r->cycle;
    u64 addr = pa((void *)t);
    r->enq++;
    if (r->enq == RING_N - 1) {
        volatile u32 *l = r->trb + (RING_N - 1) * 4;
        __asm__ volatile("" ::: "memory");
        l[3] = (6u << 10) | 2 | (u32)r->cycle;
        r->cycle ^= 1;
        r->enq = 0;
    }
    return addr;
}

/* ---------------- devices ---------------- */
#define MAXDEV 16
#define MAXEP 4
struct hidfld { int off, size, sgn, valid; };
struct hep {
    int dci, maxpkt, role; /* role: 0 none, 1 keyboard, 2 pointer */
    struct ring ring;
    u8 *buf;
    int len, rid, abs_;
    struct hidfld x, y, wheel, tip;
    int btn_off, btn_n, xmax, ymax;
};
struct udev {
    int slot, port, speed, used, nep;
    u32 *devctx, *inctx;
    struct ring ep0;
    struct hep ep[MAXEP];
};
static struct udev devs[MAXDEV];
static int port_dev[256];
static u8 *ctlbuf;

static int event_wait(u64 want_ptr, int want_cmd, u32 *code, u32 *ctlout, u64 timeout_us);

static void handle_event(volatile u32 *e);
static int process_events(u64 want_ptr, int want_cmd, u32 *code, u32 *ctlout, int *found) {
    int n = 0;
    while ((evr[evdeq * 4 + 3] & 1) == (u32)evcyc) {
        volatile u32 *e = evr + evdeq * 4;
        u32 type = (e[3] >> 10) & 63;
        u64 ptr = ((u64)e[1] << 32) | e[0];
        if (want_ptr && type == 33 && ptr == want_ptr && want_cmd) { *code = e[2] >> 24; *ctlout = e[3]; *found = 1; }
        else if (want_ptr && type == 32 && !want_cmd && ptr == want_ptr) { *code = e[2] >> 24; *ctlout = e[3]; *found = 1; }
        else handle_event(e);
        evdeq++;
        if (evdeq == RING_N) { evdeq = 0; evcyc ^= 1; }
        n++;
    }
    if (n) wr64(rt, 0x20 + 0x18, pa((void *)(evr + evdeq * 4)) | 8);
    return n;
}
static int event_wait(u64 want_ptr, int want_cmd, u32 *code, u32 *ctlout, u64 timeout_us) {
    u64 end = uptime_us() + timeout_us;
    int found = 0;
    while (uptime_us() < end) {
        process_events(want_ptr, want_cmd, code, ctlout, &found);
        if (found) return 0;
        udelay(50);
    }
    return -1;
}

static int command(u32 p0, u32 p1, u32 st, u32 ctl, u32 *slot_out) {
    u64 a = ring_push(&cmdr, p0, p1, st, ctl);
    db[0] = 0;
    u32 code = 0, c = 0;
    if (event_wait(a, 1, &code, &c, 1000000)) return -1;
    if (slot_out) *slot_out = c >> 24;
    return code == 1 ? 0 : -(int)code;
}

/* control transfer on EP0; buf must be a physical-addressable buffer (ctlbuf) */
static int ctl(struct udev *d, u8 rt_, u8 req, u16 val, u16 idx, u16 len, int in) {
    u32 s0 = rt_ | (req << 8) | ((u32)val << 16), s1 = idx | ((u32)len << 16);
    ring_push(&d->ep0, s0, s1, 8, (2u << 10) | (1u << 6) | ((len ? (in ? 3u : 2u) : 0u) << 16));
    if (len) ring_push(&d->ep0, (u32)pa(ctlbuf), (u32)(pa(ctlbuf) >> 32), len, (3u << 10) | ((in ? 1u : 0u) << 16));
    u64 a = ring_push(&d->ep0, 0, 0, 0, (4u << 10) | (1u << 5) | (((len && in) ? 0u : 1u) << 16));
    db[d->slot] = 1;
    u32 code = 0, c = 0;
    if (event_wait(a, 0, &code, &c, 1000000)) return -1;
    return (code == 1 || code == 13) ? 0 : -(int)code;
}

/* ---------------- HID report handling ---------------- */
static u32 getbits(const u8 *b, int len, int off, int size, int sgn) {
    u32 v = 0;
    for (int i = 0; i < size && i < 32; i++) {
        int bit = off + i;
        if ((bit >> 3) < len && (b[bit >> 3] >> (bit & 7)) & 1) v |= 1u << i;
    }
    if (sgn && size < 32 && (v & (1u << (size - 1)))) v |= ~0u << size;
    return v;
}

static const char hk[] = "abcdefghijklmnopqrstuvwxyz1234567890\n\x1b\b\t -=[]\\#;'`,./";
static const char hs[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ!@#$%^&*()\n\x1b\b\t _+{}|~:\"~<>?";
static int caps_on;
static u8 prev_keys[6];
static int rep_key, rep_mod;
static u64 rep_next;

static void send_str(const char *s) { while (*s) kbd_push_key((u8)*s++); }
static void emit_key(int k, int mod) {
    int shift = mod & 0x22, ctrl = mod & 0x11, alt = mod & 0x44;
    static const char *fk[] = {"\x1bOP", "\x1bOQ", "\x1bOR", "\x1bOS", "\x1b[15~", "\x1b[17~", "\x1b[18~", "\x1b[19~", "\x1b[20~", "\x1b[21~", "\x1b[23~", "\x1b[24~"};
    if (k >= 0x3A && k <= 0x45) { send_str(fk[k - 0x3A]); return; }
    switch (k) {
    case 0x4F: send_str("\x1b[C"); return;
    case 0x50: send_str("\x1b[D"); return;
    case 0x51: send_str("\x1b[B"); return;
    case 0x52: send_str("\x1b[A"); return;
    case 0x4A: send_str("\x1b[H"); return;
    case 0x4D: send_str("\x1b[F"); return;
    case 0x4B: send_str("\x1b[5~"); return;
    case 0x4E: send_str("\x1b[6~"); return;
    case 0x49: send_str("\x1b[2~"); return;
    case 0x4C: send_str("\x1b[3~"); return;
    case 0x54: kbd_push_key('/'); return;
    case 0x55: kbd_push_key('*'); return;
    case 0x56: kbd_push_key('-'); return;
    case 0x57: kbd_push_key('+'); return;
    case 0x58: kbd_push_key('\n'); return;
    case 0x63: kbd_push_key('.'); return;
    }
    if (k >= 0x59 && k <= 0x62) { kbd_push_key(k == 0x62 ? '0' : '1' + (k - 0x59)); return; }
    if (k < 4 || k - 4 >= (int)sizeof hk - 1) return;
    char c = (shift ? hs : hk)[k - 4];
    if (caps_on && k >= 4 && k <= 29) c = (char)(shift ? c + 32 : c - 32);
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

static void kbd_report(const u8 *r, int len) {
    if (len < 8) return;
    int mod = r[0];
    int newest = 0;
    for (int i = 2; i < 8; i++) {
        int k = r[i];
        if (k < 4) continue;
        int was = 0;
        for (int j = 0; j < 6; j++) if (prev_keys[j] == k) was = 1;
        if (was) continue;
        if (k == 0x39) { caps_on = !caps_on; continue; }
        emit_key(k, mod);
        newest = k;
    }
    for (int j = 0; j < 6; j++) prev_keys[j] = r[2 + j];
    if (newest) { rep_key = newest; rep_mod = mod; rep_next = uptime_us() + 500000; }
    else {
        int held = 0;
        for (int j = 0; j < 6; j++) if (prev_keys[j] == rep_key) held = 1;
        if (!held) rep_key = 0;
        rep_mod = mod;
    }
}

static void ptr_report(struct hep *e, const u8 *r, int len) {
    int base = 0;
    if (e->rid) { if (!len || r[0] != e->rid) return; base = 8; }
    int buttons = 0;
    for (int i = 0; i < e->btn_n && i < 3; i++) if (getbits(r, len, e->btn_off + base + i, 1, 0)) buttons |= 1 << i;
    if (e->tip.valid && getbits(r, len, e->tip.off + base, 1, 0)) buttons |= 1;
    int x = e->x.valid ? (int)getbits(r, len, e->x.off + base, e->x.size, e->x.sgn) : 0;
    int y = e->y.valid ? (int)getbits(r, len, e->y.off + base, e->y.size, e->y.sgn) : 0;
    int w = e->wheel.valid ? (int)getbits(r, len, e->wheel.off + base, e->wheel.size, e->wheel.sgn) : 0;
    if (e->abs_) ptr_abs_event(x, y, e->xmax, e->ymax, buttons);
    else ptr_event(x, y, w, buttons);
}

static void handle_event(volatile u32 *e) {
    u32 type = (e[3] >> 10) & 63;
    if (type == 34) { port_change = 1; return; }
    if (type != 32) return;
    u32 slot = e[3] >> 24, epid = (e[3] >> 16) & 31, code = e[2] >> 24;
    for (int i = 0; i < MAXDEV; i++) {
        struct udev *d = &devs[i];
        if (!d->used || (u32)d->slot != slot) continue;
        for (int k = 0; k < d->nep; k++) {
            struct hep *h = &d->ep[k];
            if ((u32)h->dci != epid) continue;
            int len = h->maxpkt - (int)(e[2] & 0xFFFFFF);
            if (len < 0) len = 0;
            if (code == 1 || code == 13) {
                if (h->role == 1) kbd_report(h->buf, len);
                else if (h->role == 2) ptr_report(h, h->buf, len);
            }
            if (code == 1 || code == 13 || code == 4 /*txn err*/) {
                for (int z = 0; z < h->maxpkt; z++) h->buf[z] = 0;
                ring_push(&h->ring, (u32)pa(h->buf), (u32)(pa(h->buf) >> 32), (u32)h->maxpkt, (1u << 10) | (1u << 5));
                db[d->slot] = (u32)h->dci;
            }
        }
    }
}

/* ---------------- HID report descriptor mini parser ---------------- */
static void parse_rdesc(const u8 *d, int n, struct hep *e) {
    int page = 0, rsize = 0, rcount = 0, rid = 0, lmin = 0, lmax = 0;
    int usages[32], nu = 0, umin = 0, umax = 0;
    int bitpos[16] = {0};
    int xdone = 0, ydone = 0;
    e->rid = 0;
    for (int i = 0; i < n;) {
        u8 b = d[i];
        if (b == 0xFE) { i += 3 + (i + 1 < n ? d[i + 1] : 0); continue; }
        int sz = b & 3; if (sz == 3) sz = 4;
        int tag = b >> 4, type = (b >> 2) & 3;
        int val = 0, sval = 0;
        for (int k = 0; k < sz && i + 1 + k < n; k++) val |= d[i + 1 + k] << (8 * k);
        sval = sz == 1 ? (s8)val : sz == 2 ? (s16)val : val;
        i += 1 + sz;
        if (type == 1) { /* global */
            if (tag == 0) page = val; else if (tag == 1) lmin = sval; else if (tag == 2) lmax = sval;
            else if (tag == 7) rsize = val; else if (tag == 8) { rid = val; if (rid < 16) {} } else if (tag == 9) rcount = val;
        } else if (type == 2) { /* local */
            if (tag == 0 && nu < 32) usages[nu++] = val; else if (tag == 1) umin = val; else if (tag == 2) umax = val;
        } else if (type == 0) { /* main */
            if (tag == 8) { /* input */
                int idx = rid & 15;
                int cst = val & 1, var = (val >> 1) & 1, rel = (val >> 2) & 1;
                for (int f = 0; f < rcount; f++) {
                    int off = bitpos[idx] + f * rsize;
                    int u = nu ? (f < nu ? usages[f] : usages[nu - 1]) : (umin + f <= umax ? umin + f : -1);
                    if (cst || !var) continue;
                    if (page == 9) {
                        if (!e->btn_n) { e->btn_off = off; if (rid) e->rid = rid; }
                        if (!rid || rid == e->rid) e->btn_n++;
                    } else if (page == 1 || page == 0x0D) {
                        struct hidfld *fld = u == 0x30 ? &e->x : u == 0x31 ? &e->y : (u == 0x38 && page == 1) ? &e->wheel : (u == 0x42 && page == 0x0D) ? &e->tip : NULL;
                        if (fld && !fld->valid && (!e->rid || !rid || rid == e->rid || (!e->x.valid && fld == &e->x))) {
                            fld->off = off; fld->size = rsize; fld->sgn = lmin < 0; fld->valid = 1;
                            if (rid) e->rid = rid;
                            if (fld == &e->x) { xdone = 1; e->abs_ = !rel; e->xmax = lmax; }
                            if (fld == &e->y) { ydone = 1; e->ymax = lmax; }
                        }
                    }
                }
                bitpos[idx] += rcount * rsize;
            } else if (tag == 9 || tag == 11) { /* output / feature: separate report space, no input bits */ }
            nu = 0; umin = umax = 0;
        }
    }
    (void)xdone; (void)ydone;
    if (e->abs_ && !e->xmax) e->xmax = 32767;
    if (e->abs_ && !e->ymax) e->ymax = 32767;
}

/* ---------------- enumeration ---------------- */
static void *dma(void) { return page_alloc(); }

static void fill_ep(u32 *ec, int type, int maxpkt, int interval, u64 deq, int avg) {
    ec[0] = (u32)interval << 16;
    ec[1] = (3u << 1) | ((u32)type << 3) | ((u32)maxpkt << 16);
    ec[2] = (u32)deq | 1;
    ec[3] = (u32)(deq >> 32);
    ec[4] = (u32)avg | ((u32)avg << 16);
}

static struct udev *alloc_dev(void) {
    for (int i = 0; i < MAXDEV; i++) if (!devs[i].used) { struct udev *d = &devs[i]; for (u64 k = 0; k < sizeof *d; k++) ((u8 *)d)[k] = 0; return d; }
    return NULL;
}

static int ilog2(int v) { int r = 0; while (v > 1) { v >>= 1; r++; } return r; }

static void enumerate(int port) {
    u32 sc = rd32(op, 0x400 + 0x10 * (port - 1));
    if (!(sc & 1)) return;
    if (!(sc & 2)) { /* not enabled yet (USB2): reset */
        wr32(op, 0x400 + 0x10 * (port - 1), (sc & 0x0E000000) | (1 << 9) | (1 << 4));
        for (int i = 0; i < 500; i++) { mdelay(1); sc = rd32(op, 0x400 + 0x10 * (port - 1)); if (sc & (1 << 21)) break; }
        mdelay(10);
    }
    sc = rd32(op, 0x400 + 0x10 * (port - 1));
    wr32(op, 0x400 + 0x10 * (port - 1), (sc & 0x0E000000) | (1 << 9) | (sc & 0x00FE0000)); /* ack change bits */
    sc = rd32(op, 0x400 + 0x10 * (port - 1));
    if (!(sc & 1) || !(sc & 2)) return;
    int speed = (sc >> 10) & 15;
    if (speed < 1 || speed > 4) return;
    struct udev *d = alloc_dev();
    if (!d) return;
    u32 slot = 0;
    if (command(0, 0, 0, 9u << 10, &slot) || !slot || (int)slot > maxslots) { kprintf("usb: port %d: enable slot failed\n", port); return; }
    d->slot = (int)slot; d->port = port; d->speed = speed;
    d->devctx = dma(); d->inctx = dma();
    ring_init(&d->ep0);
    dcbaa[slot] = pa(d->devctx);
    int mps0 = speed == 2 ? 8 : speed == 1 ? 8 : speed == 3 ? 64 : 512;
    u32 *ic = d->inctx;
    ic[1] = 3; /* add slot + ep0 */
    u32 *sx = ic + ctxsz / 4, *e0 = ic + 2 * ctxsz / 4;
    sx[0] = ((u32)speed << 20) | (1u << 27);
    sx[1] = (u32)port << 16;
    fill_ep(e0, 4, mps0, 0, pa((void *)d->ep0.trb), 8);
    if (command((u32)pa(ic), (u32)(pa(ic) >> 32), 0, (11u << 10) | (slot << 24), NULL)) {
        kprintf("usb: port %d: address device failed\n", port);
        command(0, 0, 0, (10u << 10) | (slot << 24), NULL);
        dcbaa[slot] = 0;
        return;
    }
    d->used = 1;
    if (speed <= 2) { /* full/low speed: learn the real max packet size of EP0 */
        if (ctl(d, 0x80, 6, 0x0100, 0, 8, 1) == 0 && ctlbuf[7] && ctlbuf[7] != mps0) {
            mps0 = ctlbuf[7];
            ic[0] = 0; ic[1] = 2;
            e0[1] = (e0[1] & 0xFFFF) | ((u32)mps0 << 16);
            command((u32)pa(ic), (u32)(pa(ic) >> 32), 0, (13u << 10) | (slot << 24), NULL);
        }
    }
    /* configuration descriptor */
    if (ctl(d, 0x80, 6, 0x0200, 0, 9, 1)) { kprintf("usb: port %d: no config descriptor\n", port); return; }
    int total = ctlbuf[2] | (ctlbuf[3] << 8), cfgval = ctlbuf[5];
    if (total > 1024) total = 1024;
    if (ctl(d, 0x80, 6, 0x0200, 0, (u16)total, 1)) return;
    u8 cfg[1024];
    for (int i = 0; i < total; i++) cfg[i] = ctlbuf[i];
    /* find HID interfaces */
    int maxdci = 1;
    int cur_if = -1, cur_cls = 0, cur_sub = 0, cur_proto = 0, cur_rlen = 0;
    struct hep *pend[MAXEP]; int pend_if[MAXEP], pend_sub[MAXEP], pend_proto[MAXEP], pend_rlen[MAXEP], npend = 0;
    for (int i = 0; i + 2 <= total && cfg[i];) {
        int l = cfg[i], t = cfg[i + 1];
        if (t == 4 && i + 9 <= total) { cur_if = cfg[i + 2]; cur_cls = cfg[i + 5]; cur_sub = cfg[i + 6]; cur_proto = cfg[i + 7]; cur_rlen = 0; }
        else if (t == 0x21 && cur_cls == 3 && i + 9 <= total) cur_rlen = cfg[i + 7] | (cfg[i + 8] << 8);
        else if (t == 5 && cur_cls == 3 && i + 7 <= total && (cfg[i + 2] & 0x80) && (cfg[i + 3] & 3) == 3 && d->nep < MAXEP && npend < MAXEP) {
            struct hep *e = &d->ep[d->nep++];
            int ea = cfg[i + 2] & 15;
            e->dci = ea * 2 + 1;
            e->maxpkt = (cfg[i + 4] | (cfg[i + 5] << 8)) & 0x7FF;
            if (e->maxpkt > 64) e->maxpkt = 64;
            if (e->maxpkt < 8) e->maxpkt = 8;
            e->len = cfg[i + 6]; /* bInterval, temporarily */
            pend[npend] = e; pend_if[npend] = cur_if; pend_sub[npend] = cur_sub; pend_proto[npend] = cur_proto; pend_rlen[npend] = cur_rlen; npend++;
            if (e->dci > maxdci) maxdci = e->dci;
        }
        i += l;
    }
    if (!npend) { d->nep = 0; return; }
    for (int i = 0; i < npend; i++) { ring_init(&pend[i]->ring); pend[i]->buf = dma(); }
    /* configure endpoints */
    for (int k = 0; k < PAGE_SZ / 4; k++) ic[k] = 0;
    ic[1] = 1;
    for (int i = 0; i < npend; i++) {
        struct hep *e = pend[i];
        ic[1] |= 1u << e->dci;
        int bi = e->len ? e->len : 1, iv;
        if (speed >= 3) iv = bi - 1; else iv = ilog2(bi) + 3;
        if (iv < 0) iv = 0; if (iv > 15) iv = 15;
        fill_ep(ic + (e->dci + 1) * ctxsz / 4, 7, e->maxpkt, iv, pa((void *)e->ring.trb), e->maxpkt);
    }
    ic[ctxsz / 4 + 0] = ((u32)speed << 20) | ((u32)maxdci << 27);
    ic[ctxsz / 4 + 1] = (u32)port << 16;
    if (command((u32)pa(ic), (u32)(pa(ic) >> 32), 0, (12u << 10) | (slot << 24), NULL)) { kprintf("usb: port %d: configure endpoint failed\n", port); d->nep = 0; return; }
    ctl(d, 0x00, 9, (u16)cfgval, 0, 0, 0); /* SET_CONFIGURATION */
    int nkbd = 0, nptr = 0;
    for (int i = 0; i < npend; i++) {
        struct hep *e = pend[i];
        int ifn = pend_if[i];
        e->len = 0;
        if (pend_sub[i] == 1) ctl(d, 0x21, 0x0B, 0, (u16)ifn, 0, 0); /* SET_PROTOCOL boot */
        ctl(d, 0x21, 0x0A, 0, (u16)ifn, 0, 0); /* SET_IDLE 0 */
        if (pend_sub[i] == 1 && pend_proto[i] == 1) e->role = 1;
        else if (pend_sub[i] == 1 && pend_proto[i] == 2) {
            e->role = 2; e->btn_off = 0; e->btn_n = 3; e->x = (struct hidfld){8, 8, 1, 1}; e->y = (struct hidfld){16, 8, 1, 1};
            if (e->maxpkt >= 4) e->wheel = (struct hidfld){24, 8, 1, 1};
        } else if (pend_rlen[i] > 0 && pend_rlen[i] <= 2048) {
            int rl = pend_rlen[i] > 4096 ? 4096 : pend_rlen[i];
            if (ctl(d, 0x81, 6, 0x2200, (u16)ifn, (u16)rl, 1) == 0) {
                parse_rdesc(ctlbuf, rl, e);
                if (e->x.valid && e->y.valid) e->role = 2;
            }
        }
        if (e->role == 1) nkbd++; else if (e->role == 2) nptr++;
        if (e->role) {
            ring_push(&e->ring, (u32)pa(e->buf), (u32)(pa(e->buf) >> 32), (u32)e->maxpkt, (1u << 10) | (1u << 5));
            db[d->slot] = (u32)e->dci;
        }
    }
    port_dev[port] = (int)(d - devs) + 1;
    boot_ok("USB: port %d (%s speed): %d keyboard(s), %d pointer(s)", port,
            speed == 4 ? "super" : speed == 3 ? "high" : speed == 2 ? "low" : "full", nkbd, nptr);
}

static void disconnect(int port) {
    int di = port_dev[port] - 1;
    port_dev[port] = 0;
    if (di < 0) return;
    struct udev *d = &devs[di];
    if (!d->used) return;
    d->used = 0;
    command(0, 0, 0, (10u << 10) | ((u32)d->slot << 24), NULL);
    dcbaa[d->slot] = 0;
    rep_key = 0;
    kprintf("usb: port %d disconnected\n", port);
}

static void scan_ports(void) {
    for (int p = 1; p <= maxports && p < 256; p++) {
        u32 sc = rd32(op, 0x400 + 0x10 * (p - 1));
        int conn = sc & 1;
        if (sc & 0x00FE0000) wr32(op, 0x400 + 0x10 * (p - 1), (sc & 0x0E000000) | (1 << 9) | (sc & 0x00FE0000));
        if (conn && !port_dev[p]) enumerate(p);
        else if (!conn && port_dev[p]) disconnect(p);
    }
}

/* ---------------- init / poll ---------------- */
static int find_xhci(int *bus, int *dev, int *fn) {
    for (int b = 0; b < 64; b++)
        for (int d = 0; d < 32; d++) {
            if ((pci_read32(b, d, 0, 0) & 0xFFFF) == 0xFFFF) continue;
            int multi = (pci_read32(b, d, 0, 0x0C) >> 16) & 0x80;
            for (int f = 0; f < (multi ? 8 : 1); f++) {
                if ((pci_read32(b, d, f, 0) & 0xFFFF) == 0xFFFF) continue;
                if ((pci_read32(b, d, f, 8) >> 8) == 0x0C0330) { *bus = b; *dev = d; *fn = f; return 1; }
            }
        }
    return 0;
}

void usb_init(void) {
    int b, d, f;
    if (!find_xhci(&b, &d, &f)) { kprintf("usb: no xHCI controller found (PS/2 input only)\n"); return; }
    u32 bar0 = pci_read32(b, d, f, 0x10), bar1 = pci_read32(b, d, f, 0x14);
    u64 base = bar0 & ~0xFULL;
    if (((bar0 >> 1) & 3) == 2) base |= (u64)bar1 << 32;
    if (!base) { kprintf("usb: xHCI has no BAR\n"); return; }
    if (base + 0x10000 > (512ULL << 30)) {
        /* above the kernel's 512 GiB identity map (PML4 slot 0): move the BAR into the 32-bit PCI hole */
        base = 0xFD000000ULL;
        pci_write32(b, d, f, 4, pci_read32(b, d, f, 4) & ~6u);
        pci_write32(b, d, f, 0x10, (u32)base | (bar0 & 0xF));
        if (((bar0 >> 1) & 3) == 2) pci_write32(b, d, f, 0x14, 0);
    }
    pci_write32(b, d, f, 4, (pci_read32(b, d, f, 4) | 6) & ~(1u << 10)); /* memory space + bus master, INTx on */
    vm_map_mmio(base, 0x10000);
    cap = (volatile u8 *)base;
    u32 caplen = rd32(cap, 0) & 0xFF;
    u32 hcs1 = rd32(cap, 4), hcs2 = rd32(cap, 8), hcc = rd32(cap, 0x10);
    maxslots = hcs1 & 0xFF; maxports = (hcs1 >> 24) & 0xFF;
    ac64 = hcc & 1; ctxsz = (hcc & 4) ? 64 : 32;
    op = cap + caplen;
    rt = cap + (rd32(cap, 0x18) & ~0x1Fu);
    db = (volatile u32 *)(cap + (rd32(cap, 0x14) & ~3u));
    /* BIOS -> OS ownership handoff */
    for (u32 off = (hcc >> 16) << 2; off && off < 0x10000;) {
        u32 v = rd32(cap, off);
        if ((v & 0xFF) == 1) {
            wr32(cap, off, v | (1u << 24));
            for (int i = 0; i < 1000 && (rd32(cap, off) & (1u << 16)); i++) mdelay(1);
            wr32(cap, off + 4, 0); /* disable SMIs */
        }
        u32 nx = (v >> 8) & 0xFF;
        if (!nx) break;
        off += nx << 2;
    }
    /* reset */
    wr32(op, 0, rd32(op, 0) & ~1u);
    for (int i = 0; i < 200 && !(rd32(op, 4) & 1); i++) mdelay(1);
    wr32(op, 0, rd32(op, 0) | 2);
    for (int i = 0; i < 500 && ((rd32(op, 0) & 2) || (rd32(op, 4) & (1u << 11))); i++) mdelay(1);
    if (rd32(op, 4) & (1u << 11)) { kprintf("usb: xHCI reset timed out\n"); return; }
    if (maxslots > MAXDEV * 4) maxslots = MAXDEV * 4;
    if (maxslots > 255) maxslots = 255;
    wr32(op, 0x38, (u32)maxslots);
    dcbaa = dma();
    ctlbuf = dma();
    u32 nsp = ((hcs2 >> 21) & 0x1F) << 5 | ((hcs2 >> 27) & 0x1F);
    if (nsp) {
        u64 *sp = dma();
        for (u32 i = 0; i < nsp && i < 512; i++) sp[i] = pa(dma());
        dcbaa[0] = pa(sp);
    }
    wr64(op, 0x30, pa(dcbaa));
    ring_init(&cmdr);
    wr64(op, 0x18, pa((void *)cmdr.trb) | 1);
    evr = dma();
    u64 *erst = dma();
    erst[0] = pa((void *)evr); erst[1] = RING_N;
    evdeq = 0; evcyc = 1;
    wr32(rt, 0x20 + 8, 1);
    wr64(rt, 0x20 + 0x18, pa((void *)evr));
    wr64(rt, 0x20 + 0x10, pa(erst));
    wr32(op, 0, rd32(op, 0) | 1); /* run */
    for (int i = 0; i < 100 && (rd32(op, 4) & 1); i++) mdelay(1);
    mdelay(100); /* let ports settle after power-on */
    (void)ac64;
    boot_ok("USB: xHCI controller at %d:%d.%d (%d ports, %d slots)", b, d, f, maxports, maxslots);
    scan_ports();
    nports_found = 1;
}

void usb_poll(void) {
    if (!nports_found) return;
    int found = 0; u32 c = 0, k = 0;
    process_events(0, 0, &c, &k, &found);
    if (port_change) { port_change = 0; scan_ports(); }
    if (rep_key) {
        u64 now = uptime_us();
        if (now >= rep_next) { emit_key(rep_key, rep_mod); rep_next = now + 33000; }
    }
}
