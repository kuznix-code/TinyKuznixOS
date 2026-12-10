/* TinyKuznixOS - ustar/GNU tar reader (the initrd). The VFS builds its tree from this iterator at boot. */
#include "../tk.h"

static const u8 *base;
static u64 total;

void tar_init(const u8 *b, u64 n) { base = b; total = n; }

static u64 oct(const u8 *p, int n) {
    u64 v = 0;
    int i = 0;
    while (i < n && (p[i] == ' ' || p[i] == 0)) i++;
    for (; i < n && p[i] >= '0' && p[i] <= '7'; i++) v = v * 8 + (p[i] - '0');
    return v;
}

/* returns 0 and fills the outputs for the next real entry, -1 at the end. name/link must hold 512 bytes. */
int tar_next(u64 *offp, char *name, char *link, const u8 **data, u64 *size, char *type, u32 *mode, u32 *rmaj, u32 *rmin) {
    static char longname[512], longlink[512];
    int have_name = 0, have_link = 0;
    u64 off = *offp;
    while (off + 512 <= total) {
        const u8 *h = base + off;
        if (!h[0]) return -1;
        u64 sz = oct(h + 124, 12);
        char t = h[156] ? (char)h[156] : '0';
        const u8 *d = h + 512;
        u64 adv = 512 + ((sz + 511) & ~511ULL);
        if (off + adv > total && sz) return -1; /* truncated archive */
        if (t == 'L' || t == 'K') {
            u64 n = sz < 511 ? sz : 511;
            char *dst = t == 'L' ? longname : longlink;
            memcpy(dst, d, n);
            dst[n] = 0;
            if (t == 'L') have_name = 1;
            else have_link = 1;
            off += adv;
            continue;
        }
        if (t == 'x' || t == 'g') { off += adv; continue; } /* pax headers: ignored */
        int k = 0;
        if (have_name) {
            for (; longname[k] && k < 511; k++) name[k] = longname[k];
        } else {
            if (h[345] && !memcmp(h + 257, "ustar", 5)) {
                for (int i = 0; i < 155 && h[345 + i] && k < 400; i++) name[k++] = (char)h[345 + i];
                name[k++] = '/';
            }
            for (int i = 0; i < 100 && h[i] && k < 511; i++) name[k++] = (char)h[i];
        }
        name[k] = 0;
        k = 0;
        if (have_link) {
            for (; longlink[k] && k < 511; k++) link[k] = longlink[k];
        } else {
            for (int i = 0; i < 100 && h[157 + i]; i++) link[k++] = (char)h[157 + i];
        }
        link[k] = 0;
        *type = t;
        *data = d;
        *size = (t == '5' || t == '2' || t == '1') ? 0 : sz;
        *mode = (u32)oct(h + 100, 8);
        *rmaj = (u32)oct(h + 329, 8);
        *rmin = (u32)oct(h + 337, 8);
        *offp = off + adv;
        return 0;
    }
    return -1;
}
