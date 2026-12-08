/* TinyKuznixOS - read-only ustar/GNU tar initrd filesystem (files, dirs, symlinks, hardlinks) */
#include "../tk.h"

static const u8 *base;
static u64 total;

void tar_init(const u8 *b, u64 n) { base = b; total = n; }

static u64 oct(const u8 *p, int n) {
    u64 v = 0;
    for (int i = 0; i < n && p[i] >= '0' && p[i] <= '7'; i++) v = v * 8 + (p[i] - '0');
    return v;
}

struct ent {
    char name[256], link[256];
    const u8 *data;
    u64 size;
    char type;
};

/* iterate: returns next header offset or 0 at end. fills e */
static u64 next(u64 off, struct ent *e) {
    char longname[256];
    int have_long = 0;
    while (off + 512 <= total) {
        const u8 *h = base + off;
        if (!h[0]) return 0;
        u64 sz = oct(h + 124, 12);
        char type = h[156] ? (char)h[156] : '0';
        const u8 *data = h + 512;
        u64 adv = 512 + ((sz + 511) & ~511ULL);
        if (type == 'L') {
            u64 n = sz < 255 ? sz : 255;
            memcpy(longname, data, n);
            longname[n] = 0;
            have_long = 1;
            off += adv;
            continue;
        }
        if (type == 'x' || type == 'g' || type == 'K') { off += adv; continue; }
        int k = 0;
        if (have_long) {
            for (; longname[k] && k < 255; k++) e->name[k] = longname[k];
        } else {
            if (h[345] && !memcmp(h + 257, "ustar", 5)) {
                for (int i = 0; i < 155 && h[345 + i]; i++) e->name[k++] = (char)h[345 + i];
                e->name[k++] = '/';
            }
            for (int i = 0; i < 100 && h[i]; i++) e->name[k++] = (char)h[i];
        }
        e->name[k] = 0;
        k = 0;
        for (int i = 0; i < 100 && h[157 + i]; i++) e->link[k++] = (char)h[157 + i];
        e->link[k] = 0;
        e->type = type;
        e->data = data;
        e->size = sz;
        return off + adv;
    }
    return 0;
}

/* strip leading "./" and "/" and trailing "/" in place into out */
static void norm(const char *in, char *out) {
    while (*in == '/' || (in[0] == '.' && in[1] == '/')) in += (*in == '/') ? 1 : 2;
    if (in[0] == '.' && !in[1]) in++;
    int n = 0;
    while (*in && n < 255) out[n++] = *in++;
    while (n > 0 && out[n - 1] == '/') n--;
    out[n] = 0;
}

/* resolve symlink `link` found at entry path `cur` into a normalized root-relative path in out[512] */
static void link_target(const char *cur, const char *link, char *out) {
    char tgt[512];
    int n = 0;
    if (link[0] != '/') {
        int sl = -1;
        for (int i = 0; cur[i]; i++) if (cur[i] == '/') sl = i;
        for (int i = 0; i <= sl; i++) tgt[n++] = cur[i];
    }
    for (int i = 0; link[i] && n < 500; i++) tgt[n++] = link[i];
    tgt[n] = 0;
    int o = 0;
    for (char *p = tgt; *p;) {
        while (*p == '/') p++;
        char *q = p;
        while (*q && *q != '/') q++;
        int L = (int)(q - p);
        if (L == 2 && p[0] == '.' && p[1] == '.') { if (o) o--; while (o > 0 && out[o - 1] != '/') o--; }
        else if (L > 0 && !(L == 1 && p[0] == '.')) { for (int i = 0; i < L && o < 500; i++) out[o++] = p[i]; out[o++] = '/'; }
        p = *q ? q + 1 : q;
    }
    if (o && out[o - 1] == '/') o--;
    out[o] = 0;
}

static int lookup(const char *path, const u8 **data, u64 *size, int *isdir, int depth) {
    char want[256], cur[256], res[512];
    norm(path, want);
    if (!want[0]) { *isdir = 1; *data = NULL; *size = 0; return 0; }
    struct ent e;
    int dirhit = 0;
    u64 wl = strlen(want);
    for (u64 off = 0; (off = next(off, &e));) {
        norm(e.name, cur);
        if (!strcmp(cur, want)) {
            if (e.type == '5') { *isdir = 1; *data = NULL; *size = 0; return 0; }
            if ((e.type == '2' || e.type == '1') && depth < 8) {
                if (e.type == '2') link_target(cur, e.link, res);
                else norm(e.link, res);
                return lookup(res, data, size, isdir, depth + 1);
            }
            *isdir = 0; *data = e.data; *size = e.size;
            return 0;
        }
        if (!strncmp(cur, want, wl) && cur[wl] == '/') dirhit = 1;
    }
    if (dirhit) { *isdir = 1; *data = NULL; *size = 0; return 0; }
    /* an intermediate component may be a symlink to a directory (e.g. /lib -> usr/lib) */
    if (depth < 8) {
        for (u64 off = 0; (off = next(off, &e));) {
            if (e.type != '2') continue;
            norm(e.name, cur);
            u64 cl = strlen(cur);
            if (cl && cl < wl && !strncmp(cur, want, cl) && want[cl] == '/') {
                link_target(cur, e.link, res);
                u64 rl = strlen(res);
                if (rl + (wl - cl) + 1 >= sizeof res) return -1;
                memcpy(res + rl, want + cl, wl - cl + 1);
                return lookup(res, data, size, isdir, depth + 1);
            }
        }
    }
    return -1;
}

int tar_lookup(const char *path, const u8 **data, u64 *size, int *isdir) {
    return lookup(path, data, size, isdir, 0);
}

int tar_readdir(const char *dir, u64 idx, char *name, int *isdir) {
    char d[256], cur[256];
    norm(dir, d);
    u64 dl = strlen(d);
    struct ent e;
    u64 n = 0;
    for (u64 off = 0; (off = next(off, &e));) {
        norm(e.name, cur);
        const char *rest = cur;
        if (dl) {
            if (strncmp(cur, d, dl) || cur[dl] != '/') continue;
            rest = cur + dl + 1;
        }
        if (!*rest) continue;
        int slash = 0;
        for (const char *p = rest; *p; p++) if (*p == '/') slash = 1;
        if (slash) continue;
        if (n++ == idx) {
            int i = 0;
            while (rest[i] && i < 63) { name[i] = rest[i]; i++; }
            name[i] = 0;
            *isdir = e.type == '5';
            return 0;
        }
    }
    return -1;
}
