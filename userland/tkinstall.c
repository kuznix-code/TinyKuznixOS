#define _GNU_SOURCE
/* tkinstall / tkupdate - TinyKuznixOS installer and updater (one multi-call binary).
 *
 *   tkinstall [--disk DEV] [--packs a,b|all|none] [--esp-mb N] [--no-bios] [--payload FILE] [--yes]
 *   tkupdate  [--check] [--url BASE_URL] [--file PAYLOAD] [--disk DEV] [--yes]
 *
 * The installer writes a GPT (BIOS-boot partition + EFI system partition), a FAT32 ESP holding the kernel
 * (EFI/BOOT/BOOTX64.EFI for UEFI, tkkernel.bin + GRUB for legacy BIOS) and initrd.tar, and optional Alpine packages
 * repacked into that initrd.  The root file system is the initrd (RAM), exactly like the live ISO.
 * The updater replaces kernel + initrd on an installed disk, re-applying the recorded packages.
 *
 * A "payload" is a tar:  VERSION  BOOTX64.EFI  tkkernel.bin  boot.img  core.img  [initrd.tar]  [packs/index packs/NAME.tar]
 * The live system carries one at /usr/share/tkinstall/payload.tar (without initrd.tar: the running initrd is the base). */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define VERSION_STR "0.2.0.beta4"
#define LIVE_PAYLOAD "/usr/share/tkinstall/payload.tar"
#define LIVE_DIR_PREFIX "usr/share/tkinstall"
#define ESP_NAME "TinyKuznixOS ESP"

typedef struct { uint8_t *p; size_t n; } blob;

static void die(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    fprintf(stderr, "\n\033[31mError:\033[0m ");
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}
static void *xmalloc(size_t n) { void *p = malloc(n ? n : 1); if (!p) die("out of memory (%zu bytes)", n); return p; }
static void *xcalloc(size_t n) { void *p = calloc(1, n ? n : 1); if (!p) die("out of memory (%zu bytes)", n); return p; }
static void le16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void le32(uint8_t *p, uint32_t v) { le16(p, v); le16(p + 2, v >> 16); }
static void le64(uint8_t *p, uint64_t v) { le32(p, (uint32_t)v); le32(p + 4, (uint32_t)(v >> 32)); }
static uint32_t rd16(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8; }
static uint32_t rd32(const uint8_t *p) { return rd16(p) | rd16(p + 2) << 16; }
static uint64_t rd64(const uint8_t *p) { return rd32(p) | (uint64_t)rd32(p + 4) << 32; }

/* ------------------------------------------------------------------ checksums */
static uint32_t crc32(const void *data, size_t n) {
    static uint32_t t[256];
    if (!t[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; t[i] = c; }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = t[(c ^ ((const uint8_t *)data)[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

struct sha { uint32_t h[8]; uint8_t buf[64]; uint64_t len; size_t fill; };
static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
static void sha_block(struct sha *s, const uint8_t *p) {
    uint32_t w[64], a, b, c, d, e, f, g, h;
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3), s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    a = s->h[0]; b = s->h[1]; c = s->h[2]; d = s->h[3]; e = s->h[4]; f = s->h[5]; g = s->h[6]; h = s->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K256[i] + w[i];
        uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}
static void sha_hex(const void *data, size_t n, char out[65]) {
    struct sha s = {{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19}, {0}, 0, 0};
    const uint8_t *p = data;
    size_t i = 0;
    for (; i + 64 <= n; i += 64) sha_block(&s, p + i);
    uint8_t last[128] = {0};
    size_t rem = n - i;
    memcpy(last, p + i, rem);
    last[rem] = 0x80;
    size_t tot = rem + 9 <= 64 ? 64 : 128;
    uint64_t bits = (uint64_t)n * 8;
    for (int k = 0; k < 8; k++) last[tot - 1 - k] = (uint8_t)(bits >> (8 * k));
    sha_block(&s, last);
    if (tot == 128) sha_block(&s, last + 64);
    for (int k = 0; k < 8; k++) snprintf(out + 8 * k, 9, "%08x", s.h[k]);
}

/* ------------------------------------------------------------------ files */
static blob slurp(const char *path) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) die("cannot open %s: %s", path, strerror(errno));
    off_t sz = lseek(fd, 0, SEEK_END);
    lseek(fd, 0, SEEK_SET);
    if (sz < 0) die("cannot size %s", path);
    blob b = {xmalloc((size_t)sz + 1), 0};
    while (b.n < (size_t)sz) {
        ssize_t r = read(fd, b.p + b.n, (size_t)sz - b.n > (1u << 20) ? (1u << 20) : (size_t)sz - b.n);
        if (r <= 0) die("read error on %s: %s", path, strerror(errno));
        b.n += (size_t)r;
    }
    b.p[b.n] = 0;
    close(fd);
    return b;
}
/* ------------------------------------------------------------------ tar */
static uint64_t tar_oct(const uint8_t *p, int n) { uint64_t v = 0; for (int i = 0; i < n && p[i] >= '0' && p[i] <= '7'; i++) v = v * 8 + (uint64_t)(p[i] - '0'); return v; }

/* one logical entry: raw bytes [start, end) include any GNU long-name headers in front of the real header */
struct tent { size_t start, end, hdr, dsize; char name[600]; char type; };
static int tar_next(blob t, size_t *pos, struct tent *e) {
    char longname[600]; int have = 0;
    size_t start = *pos;
    while (*pos + 512 <= t.n) {
        const uint8_t *h = t.p + *pos;
        if (!h[0]) return 0;
        size_t sz = (size_t)tar_oct(h + 124, 12);
        char ty = h[156] ? (char)h[156] : '0';
        size_t adv = 512 + ((sz + 511) & ~(size_t)511);
        if (*pos + 512 + sz > t.n) die("truncated tar archive");
        if (ty == 'L') { size_t n = sz < 599 ? sz : 599; memcpy(longname, h + 512, n); longname[n] = 0; have = 1; *pos += adv; continue; }
        if (ty == 'K' || ty == 'x' || ty == 'g') { *pos += adv; continue; }
        e->hdr = *pos; e->dsize = sz; e->type = ty; e->start = start;
        if (have) strcpy(e->name, longname);
        else {
            size_t k = 0;
            if (h[345] && !memcmp(h + 257, "ustar", 5)) { for (int i = 0; i < 155 && h[345 + i]; i++) e->name[k++] = (char)h[345 + i]; e->name[k++] = '/'; }
            for (int i = 0; i < 100 && h[i]; i++) e->name[k++] = (char)h[i];
            e->name[k] = 0;
        }
        size_t l = strlen(e->name);
        while (l > 1 && e->name[l - 1] == '/') e->name[--l] = 0;
        if (!strncmp(e->name, "./", 2) && e->name[2]) memmove(e->name, e->name + 2, strlen(e->name) - 1);
        *pos += adv;
        e->end = *pos;
        return 1;
    }
    return 0;
}
static int tar_find(blob t, const char *name, blob *out) {
    size_t pos = 0; struct tent e;
    while (tar_next(t, &pos, &e))
        if (!strcmp(e.name, name) && e.type != '5') { out->p = t.p + e.hdr + 512; out->n = e.dsize; return 1; }
    return 0;
}

struct obuf { uint8_t *p; size_t n, cap; };
static void ob_add(struct obuf *o, const void *d, size_t n) {
    if (o->n + n > o->cap) { o->cap = (o->n + n) * 2 + 65536; o->p = realloc(o->p, o->cap); if (!o->p) die("out of memory"); }
    memcpy(o->p + o->n, d, n); o->n += n;
}
static void ob_end(struct obuf *o) { static uint8_t z[1024]; ob_add(o, z, sizeof z); }

/* name set for duplicate handling */
struct nameset { char **v; size_t n, cap; };
static void ns_add(struct nameset *s, const char *n) { if (s->n == s->cap) { s->cap = s->cap ? s->cap * 2 : 256; s->v = realloc(s->v, s->cap * sizeof *s->v); } s->v[s->n++] = strdup(n); }
static int ns_has(struct nameset *s, const char *n) { for (size_t i = 0; i < s->n; i++) if (!strcmp(s->v[i], n)) return 1; return 0; }

/* copy `src` entries into `o`; entries named under skip_prefix are dropped, and entries listed in `drop` too (files only) */
static void tar_copy(struct obuf *o, blob src, const char *skip_prefix, struct nameset *drop, struct nameset *have_dirs, struct nameset *seen) {
    size_t pos = 0; struct tent e;
    while (tar_next(src, &pos, &e)) {
        if (skip_prefix && !strncmp(e.name, skip_prefix, strlen(skip_prefix)) && (e.name[strlen(skip_prefix)] == 0 || e.name[strlen(skip_prefix)] == '/')) continue;
        if (drop && e.type != '5' && ns_has(drop, e.name)) continue;
        if (have_dirs && e.type == '5' && ns_has(have_dirs, e.name)) continue;
        ob_add(o, src.p + e.start, e.end - e.start);
        if (seen && e.type == '5') ns_add(seen, e.name);
    }
}
static void tar_names(blob src, struct nameset *files, struct nameset *dirs) {
    size_t pos = 0; struct tent e;
    while (tar_next(src, &pos, &e)) ns_add(e.type == '5' ? dirs : files, e.name);
}

/* ------------------------------------------------------------------ block device */
static int dfd = -1;
static uint64_t dsize;
static uint32_t dssz = 512;
static char dname[32];

static void dseek_rw(uint64_t off, void *buf, size_t n, int wr) {
    if (lseek(dfd, (off_t)off, SEEK_SET) < 0) die("seek failed on /dev/%s", dname);
    uint8_t *p = buf;
    while (n) {
        size_t c = n > (1u << 20) ? (1u << 20) : n;
        ssize_t r = wr ? write(dfd, p, c) : read(dfd, p, c);
        if (r <= 0) die("%s error on /dev/%s at byte %llu: %s", wr ? "write" : "read", dname, (unsigned long long)off, r < 0 ? strerror(errno) : "short transfer");
        p += r; n -= (size_t)r; off += (uint64_t)r;
    }
}
static void dread(uint64_t off, void *b, size_t n) { dseek_rw(off, b, n, 0); }
static void dwrite(uint64_t off, const void *b, size_t n) { dseek_rw(off, (void *)b, n, 1); }
static void dzero(uint64_t off, uint64_t n) {
    static uint8_t z[1 << 20];
    while (n) { size_t c = n > sizeof z ? sizeof z : (size_t)n; dwrite(off, z, c); off += c; n -= c; }
}
static void dopen(const char *name) {
    snprintf(dname, sizeof dname, "%s", name);
    char path[64]; snprintf(path, sizeof path, "/dev/%s", name);
    dfd = open(path, O_RDWR);
    if (dfd < 0) die("cannot open %s: %s", path, strerror(errno));
    dsize = (uint64_t)lseek(dfd, 0, SEEK_END);
    lseek(dfd, 0, SEEK_SET);
    uint32_t ss = 512;
    if (ioctl(dfd, 0x1268 /* BLKSSZGET */, &ss) == 0 && ss >= 512 && ss <= 4096) dssz = ss; else dssz = 512;
}

struct disk { char name[32]; uint64_t bytes; int ro; };
static int list_disks(struct disk *d, int max) {
    FILE *f = fopen("/proc/partitions", "r");
    if (!f) die("cannot read /proc/partitions");
    char line[256]; int n = 0;
    while (fgets(line, sizeof line, f) && n < max) {
        unsigned maj, min; unsigned long long blocks; char nm[32];
        if (sscanf(line, "%u %u %llu %31s", &maj, &min, &blocks, nm) != 4) continue;
        if (!strcmp(nm, "initrd")) continue;
        snprintf(d[n].name, sizeof d[n].name, "%s", nm); d[n].bytes = blocks * 1024; d[n].ro = 0; n++;
    }
    fclose(f);
    return n;
}

/* ------------------------------------------------------------------ GPT */
static const uint8_t GUID_ESP[16] = {0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11, 0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B};
static const uint8_t GUID_BIOS[16] = {0x48, 0x61, 0x68, 0x21, 0x49, 0x64, 0x6F, 0x6E, 0x74, 0x4E, 0x65, 0x65, 0x64, 0x45, 0x49, 0x46};
struct gpart { uint64_t first, last; uint8_t type[16], guid[16]; char name[40]; uint8_t raw[128]; int fixed, slot, has_raw; };
static uint8_t keep_dguid[16]; static int have_dguid, write_mbr = 1;

static void rand_bytes(uint8_t *p, size_t n) {
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0 && read(fd, p, n) == (ssize_t)n) { close(fd); return; }
    if (fd >= 0) close(fd);
    for (size_t i = 0; i < n; i++) p[i] = (uint8_t)(rand() >> 7);
}
static void put_guid_v4(uint8_t g[16]) { rand_bytes(g, 16); g[7] = (g[7] & 0x0F) | 0x40; g[8] = (g[8] & 0x3F) | 0x80; }

/* write protective MBR + primary and backup GPT with the given partitions */
static void gpt_write(struct gpart *parts, int np) {
    uint64_t last = dsize / dssz - 1;
    uint32_t entsec = 16384 / dssz;
    uint8_t *ents = xcalloc(16384);
    for (int i = 0; i < np; i++) {
        uint8_t *e = ents + 128 * (parts[i].fixed ? parts[i].slot : i);
        if (parts[i].has_raw) { memcpy(e, parts[i].raw, 128); continue; } /* untouched foreign partition: keep every byte (attributes, UTF-16 name) */
        memcpy(e, parts[i].type, 16); memcpy(e + 16, parts[i].guid, 16);
        le64(e + 32, parts[i].first); le64(e + 40, parts[i].last);
        for (size_t k = 0; k < strlen(parts[i].name) && k < 36; k++) le16(e + 56 + 2 * k, (uint8_t)parts[i].name[k]);
    }
    uint8_t dguid[16]; if (have_dguid) memcpy(dguid, keep_dguid, 16); else put_guid_v4(dguid);
    uint32_t ecrc = crc32(ents, 16384);
    for (int pass = 0; pass < 2; pass++) { /* 0 = primary, 1 = backup */
        uint8_t *h = xcalloc(dssz);
        memcpy(h, "EFI PART", 8); le32(h + 8, 0x00010000); le32(h + 12, 92);
        le64(h + 24, pass ? last : 1); le64(h + 32, pass ? 1 : last);
        le64(h + 40, 2 + entsec); le64(h + 48, last - entsec - 1);
        memcpy(h + 56, dguid, 16);
        le64(h + 72, pass ? last - entsec : 2); le32(h + 80, 128); le32(h + 84, 128); le32(h + 88, ecrc);
        le32(h + 16, crc32(h, 92));
        dwrite((uint64_t)(pass ? last - entsec : 2) * dssz, ents, 16384);
        dwrite((uint64_t)(pass ? last : 1) * dssz, h, dssz);
        free(h);
    }
    if (!write_mbr) { free(ents); return; } /* alongside other systems: leave their (hybrid) MBR alone */
    uint8_t mbr[512] = {0};
    mbr[446 + 4] = 0xEE; mbr[446 + 2] = 2; mbr[446 + 1] = 0; mbr[446 + 5] = 0xFF; mbr[446 + 6] = 0xFF; mbr[446 + 7] = 0xFF;
    le32(mbr + 446 + 8, 1); le32(mbr + 446 + 12, last > 0xFFFFFFFEull ? 0xFFFFFFFFu : (uint32_t)last);
    mbr[510] = 0x55; mbr[511] = 0xAA;
    dwrite(0, mbr, 512);
    free(ents);
}


static void human(uint64_t b, char *o, size_t n);
/* ---- reading an existing GPT, free space, partition editor (install alongside other systems) ---- */
static int gpt_read(struct gpart *parts, int *np, uint64_t *ufirst, uint64_t *ulast) {
    uint8_t *h = xmalloc(dssz);
    dread((uint64_t)dssz, h, dssz);
    if (memcmp(h, "EFI PART", 8)) { free(h); return 0; }
    uint64_t elba = rd64(h + 72); uint32_t ne = rd32(h + 80), es = rd32(h + 84);
    *ufirst = rd64(h + 40); *ulast = rd64(h + 48);
    memcpy(keep_dguid, h + 56, 16); have_dguid = 1;
    free(h);
    if (ne != 128 || es != 128 || elba != 2) return 0; /* only the standard layout that gpt_write() reproduces */
    uint8_t *e = xmalloc((size_t)ne * es);
    dread(elba * dssz, e, (size_t)ne * es);
    *np = 0;
    static const uint8_t zero[16];
    for (uint32_t i = 0; i < ne; i++) {
        uint8_t *q = e + (size_t)i * es;
        if (!memcmp(q, zero, 16)) continue;
        struct gpart *g = &parts[(*np)++]; memset(g, 0, sizeof *g);
        memcpy(g->type, q, 16); memcpy(g->guid, q + 16, 16); g->first = rd64(q + 32); g->last = rd64(q + 40);
        for (int k = 0; k < 36; k++) { uint32_t c = rd16(q + 56 + 2 * k); if (!c) break; g->name[k] = c < 128 && c >= 32 ? (char)c : '?'; }
        memcpy(g->raw, q, 128); g->has_raw = g->fixed = 1; g->slot = (int)i;
    }
    free(e);
    return 1;
}
static int mbr_has_partitions(void) { /* a non-GPT disk with an MBR partition table */
    uint8_t m[512]; dread(0, m, 512);
    if (m[510] != 0x55 || m[511] != 0xAA) return 0;
    for (int i = 0; i < 4; i++) if (m[446 + 16 * i + 4]) return 1;
    return 0;
}
static const char *ptype(const uint8_t *t) {
    static const struct { uint8_t g[16]; const char *n; } k[] = {
        {{0x28,0x73,0x2A,0xC1,0x1F,0xF8,0xD2,0x11,0xBA,0x4B,0x00,0xA0,0xC9,0x3E,0xC9,0x3B}, "EFI System"},
        {{0xA2,0xA0,0xD0,0xEB,0xE5,0xB9,0x33,0x44,0x87,0xC0,0x68,0xB6,0xB7,0x26,0x99,0xC7}, "Microsoft basic data"},
        {{0xAF,0x3D,0xC6,0x0F,0x83,0x84,0x72,0x47,0x8E,0x79,0x3D,0x69,0xD8,0x47,0x7D,0xE4}, "Linux filesystem"},
        {{0x16,0xE3,0xC9,0xE3,0x5C,0x0B,0xB8,0x4D,0x81,0x7D,0xF9,0x2D,0xF0,0x02,0x15,0xAE}, "Microsoft reserved"},
        {{0xA4,0xBB,0x94,0xDE,0xD1,0x06,0x40,0x4D,0xA1,0x6A,0xBF,0xD5,0x01,0x79,0xD6,0xAC}, "Windows recovery"},
        {{0x48,0x61,0x68,0x21,0x49,0x64,0x6F,0x6E,0x74,0x4E,0x65,0x65,0x64,0x45,0x49,0x46}, "BIOS boot"},
    };
    for (unsigned i = 0; i < sizeof k / sizeof *k; i++) if (!memcmp(k[i].g, t, 16)) return k[i].n;
    return "other";
}
struct gap { uint64_t first, last; };
static int cmp_part(const void *a, const void *b) { uint64_t x = ((const struct gpart *)a)->first, y = ((const struct gpart *)b)->first; return x < y ? -1 : x > y; }
/* free regions >= 40 MiB, 1 MiB aligned */
static int find_gaps(struct gpart *parts, int np, uint64_t uf, uint64_t ul, struct gap *g, int max) {
    uint64_t mib = (1u << 20) / dssz, minsec = 40 * mib;
    struct gpart *s = xmalloc(sizeof *s * (size_t)(np + 1));
    memcpy(s, parts, sizeof *s * (size_t)np);
    qsort(s, (size_t)np, sizeof *s, cmp_part);
    int n = 0; uint64_t cur = uf;
    for (int i = 0; i <= np; i++) {
        uint64_t end = i < np ? s[i].first : ul + 1;
        uint64_t a = (cur + mib - 1) / mib * mib, b = end / mib * mib; /* [a, b) */
        if (b > a && b - a >= minsec && n < max) { g[n].first = a; g[n].last = b - 1; n++; }
        if (i < np && s[i].last + 1 > cur) cur = s[i].last + 1;
    }
    free(s);
    return n;
}
static void show_table(struct gpart *parts, int np, struct gap *g, int ng) {
    printf("\n  %-3s %-22s %-11s %s\n", "No.", "Type", "Size", "Name");
    for (int i = 0; i < np; i++) { char h[32]; human((parts[i].last - parts[i].first + 1) * dssz, h, sizeof h); printf("  %-3d %-22s %-11s %s\n", parts[i].slot + 1, ptype(parts[i].type), h, parts[i].name); }
    for (int i = 0; i < ng; i++) { char h[32]; human((g[i].last - g[i].first + 1) * dssz, h, sizeof h); printf("  free space %c: %s\n", 'A' + i, h); }
    printf("\n");
}

/* find the installed ESP partitions on the currently open disk: returns first LBA/count or 0 */
static int gpt_find_esp(uint64_t *first, uint64_t *count) {
    uint8_t *h = xmalloc(dssz);
    dread((uint64_t)dssz, h, dssz);
    if (memcmp(h, "EFI PART", 8)) { free(h); return 0; }
    uint64_t elba = rd64(h + 72); uint32_t ne = rd32(h + 80), es = rd32(h + 84);
    free(h);
    if (ne > 256 || es < 128 || es > 512) return 0;
    uint8_t *e = xmalloc((size_t)ne * es);
    dread(elba * dssz, e, (size_t)ne * es);
    for (uint32_t i = 0; i < ne; i++) {
        uint8_t *p = e + (size_t)i * es;
        if (memcmp(p, GUID_ESP, 16)) continue;
        char nm[40] = {0};
        for (int k = 0; k < 36; k++) { uint32_t c = rd16(p + 56 + 2 * k); if (!c) break; nm[k] = (char)c; }
        if (strcmp(nm, ESP_NAME)) continue;
        *first = rd64(p + 32); *count = rd64(p + 40) - rd64(p + 32) + 1;
        free(e);
        return 1;
    }
    free(e);
    return 0;
}

/* ------------------------------------------------------------------ FAT32 */
struct fat {
    uint64_t base, fat0, fat1, data;
    uint32_t ssz, spc, rsvd, fatsz, nclus, rootcl, csz, hint, dlo, dhi;
    uint32_t *fat;
};
static struct fat F;
#define FAT_EOC 0x0FFFFFF8u

static void fat_dirty(uint32_t c) {
    uint32_t s = c * 4 / F.ssz;
    if (F.dlo == 0xFFFFFFFFu || s < F.dlo) F.dlo = s;
    if (F.dhi == 0xFFFFFFFFu || s > F.dhi) F.dhi = s;
}
static void fat_flush(void) {
    if (F.dlo == 0xFFFFFFFFu || F.dhi == 0xFFFFFFFFu || F.dlo > F.dhi) return;
    size_t off = (size_t)F.dlo * F.ssz, n = (size_t)(F.dhi - F.dlo + 1) * F.ssz;
    dwrite(F.fat0 + off, (uint8_t *)F.fat + off, n);
    dwrite(F.fat1 + off, (uint8_t *)F.fat + off, n);
    F.dlo = 0xFFFFFFFFu; F.dhi = 0xFFFFFFFFu;
}
static uint64_t clus_off(uint32_t c) { return F.data + (uint64_t)(c - 2) * F.csz; }

static void fat_geometry(uint32_t ssz, uint64_t nsec, uint32_t *spc, uint32_t *fatsz, uint32_t *nclus) {
    for (uint32_t s = 64; s >= 1; s >>= 1) {
        uint64_t nc = (nsec - 32) / s;
        uint32_t fs = (uint32_t)(((nc + 2) * 4 + ssz - 1) / ssz);
        nc = (nsec - 32 - 2ull * fs) / s;
        if (nc >= 65525 && nc < 0x0FFFFFF0) { *spc = s; *fatsz = fs; *nclus = (uint32_t)nc; return; }
        if (s == 1) break;
    }
    die("partition of %llu sectors is too small for FAT32 (need at least ~34 MiB)", (unsigned long long)nsec);
}

static void fat_load_state(void) {
    F.fat0 = F.base + (uint64_t)F.rsvd * F.ssz;
    F.fat1 = F.fat0 + (uint64_t)F.fatsz * F.ssz;
    F.data = F.fat1 + (uint64_t)F.fatsz * F.ssz;
    F.csz = F.spc * F.ssz;
    F.dlo = F.dhi = 0xFFFFFFFFu;
    F.hint = 3;
}

static void fat_mkfs(uint64_t first_lba, uint64_t nsec, const char *label) {
    memset(&F, 0, sizeof F);
    F.ssz = dssz; F.base = first_lba * dssz; F.rsvd = 32; F.rootcl = 2;
    fat_geometry(dssz, nsec, &F.spc, &F.fatsz, &F.nclus);
    fat_load_state();
    uint8_t *bs = xcalloc(dssz), *fi = xcalloc(dssz);
    bs[0] = 0xEB; bs[1] = 0x58; bs[2] = 0x90; memcpy(bs + 3, "TKOS    ", 8);
    le16(bs + 11, dssz); bs[13] = (uint8_t)F.spc; le16(bs + 14, F.rsvd); bs[16] = 2; le16(bs + 17, 0); le16(bs + 19, 0); bs[21] = 0xF8; le16(bs + 22, 0);
    le16(bs + 24, 63); le16(bs + 26, 255); le32(bs + 28, (uint32_t)first_lba);
    le32(bs + 32, (uint32_t)nsec); le32(bs + 36, F.fatsz); le16(bs + 40, 0); le16(bs + 42, 0); le32(bs + 44, 2); le16(bs + 48, 1); le16(bs + 50, 6);
    bs[64] = 0x80; bs[66] = 0x29;
    uint8_t id[4]; rand_bytes(id, 4); memcpy(bs + 67, id, 4);
    memset(bs + 71, ' ', 11); memcpy(bs + 71, label, strlen(label) > 11 ? 11 : strlen(label)); memcpy(bs + 82, "FAT32   ", 8);
    bs[510] = 0x55; bs[511] = 0xAA;
    le32(fi, 0x41615252); le32(fi + 484, 0x61417272); le32(fi + 488, 0xFFFFFFFFu); le32(fi + 492, 0xFFFFFFFFu); le32(fi + 508, 0xAA550000u);
    dzero(F.base, (uint64_t)F.rsvd * dssz);
    dwrite(F.base, bs, dssz); dwrite(F.base + dssz, fi, dssz);
    dwrite(F.base + 6ull * dssz, bs, dssz); dwrite(F.base + 7ull * dssz, fi, dssz);
    free(bs); free(fi);
    dzero(F.fat0, 2ull * F.fatsz * dssz); /* both FAT copies */
    dzero(clus_off(2), F.csz);            /* root directory, starting with the volume label entry */
    { uint8_t vl[32] = {0}; memset(vl, ' ', 11); memcpy(vl, label, strlen(label) > 11 ? 11 : strlen(label)); vl[11] = 0x08; dwrite(clus_off(2), vl, 32); }
    F.fat = xcalloc((size_t)F.fatsz * dssz);
    F.fat[0] = 0x0FFFFFF8; F.fat[1] = 0x0FFFFFFF; F.fat[2] = 0x0FFFFFFF;
    F.dlo = 0; F.dhi = 0;
    fat_flush();
}

static int fat_open(uint64_t first_lba) {
    memset(&F, 0, sizeof F);
    uint8_t *bs = xmalloc(dssz);
    dread(first_lba * dssz, bs, dssz);
    if (memcmp(bs + 82, "FAT32   ", 8) || bs[510] != 0x55) { free(bs); return 0; }
    F.ssz = rd16(bs + 11); F.spc = bs[13]; F.rsvd = rd16(bs + 14); F.fatsz = rd32(bs + 36); F.rootcl = rd32(bs + 44);
    uint32_t tot = rd32(bs + 32);
    free(bs);
    if (F.ssz != dssz || !F.spc || !F.fatsz) return 0;
    F.base = first_lba * dssz;
    F.nclus = (tot - F.rsvd - 2 * F.fatsz) / F.spc;
    fat_load_state();
    F.fat = xmalloc((size_t)F.fatsz * dssz);
    dread(F.fat0, F.fat, (size_t)F.fatsz * dssz);
    return 1;
}

static uint32_t fat_alloc(uint32_t n) {
    uint32_t first = 0, prev = 0, got = 0;
    for (uint32_t pass = 0; pass < 2 && got < n; pass++) {
        uint32_t c = pass ? 3 : F.hint, end = pass ? F.hint : F.nclus + 2;
        for (; c < end && got < n; c++) {
            if (F.fat[c]) continue;
            if (prev) { F.fat[prev] = c; fat_dirty(prev); } else first = c;
            F.fat[c] = 0x0FFFFFFF; fat_dirty(c);
            prev = c; got++;
        }
    }
    if (got < n) {
        for (uint32_t c = first; c && c < F.nclus + 2;) { uint32_t nx = F.fat[c]; F.fat[c] = 0; fat_dirty(c); if (nx >= FAT_EOC) break; c = nx; }
        die("the EFI system partition is full");
    }
    F.hint = prev + 1;
    return first;
}
static void fat_free_chain(uint32_t c) {
    while (c >= 3 && c < F.nclus + 2) { uint32_t nx = F.fat[c]; F.fat[c] = 0; fat_dirty(c); if (nx >= FAT_EOC || !nx) break; c = nx; }
}
static void fat_write_data(uint32_t c, const uint8_t *d, size_t len) {
    while (len && c >= 2 && c < F.nclus + 2) {
        uint32_t run = 1;
        while (F.fat[c + run - 1] == c + run && (size_t)run * F.csz < len) run++;
        size_t n = (size_t)run * F.csz < len ? (size_t)run * F.csz : len;
        dwrite(clus_off(c), d, n);
        d += n; len -= n;
        uint32_t nx = F.fat[c + run - 1];
        c = nx;
        if (nx >= FAT_EOC) break;
    }
}
static void to83(const char *s, char out[11]) {
    memset(out, ' ', 11);
    const char *dot = strrchr(s, '.');
    size_t bl = dot ? (size_t)(dot - s) : strlen(s), el = dot ? strlen(dot + 1) : 0;
    if (bl == 0 || bl > 8 || el > 3) die("internal: name '%s' is not 8.3", s);
    for (size_t i = 0; i < bl; i++) out[i] = (char)toupper((unsigned char)s[i]);
    for (size_t i = 0; i < el; i++) out[8 + i] = (char)toupper((unsigned char)dot[1 + i]);
}
static void dos_stamp(uint16_t *date, uint16_t *tm) {
    time_t t = time(NULL); struct tm g; gmtime_r(&t, &g);
    if (g.tm_year < 80) { *date = (1 << 5) | 1; *tm = 0; return; }
    *date = (uint16_t)(((g.tm_year - 80) << 9) | ((g.tm_mon + 1) << 5) | g.tm_mday);
    *tm = (uint16_t)((g.tm_hour << 11) | (g.tm_min << 5) | (g.tm_sec / 2));
}

struct dloc { uint64_t off; uint8_t ent[32]; int found; };
/* look for `name` in directory `dircl`; if absent, returns a free slot (extending the directory when it is full) */
static void dir_find(uint32_t dircl, const char name[11], struct dloc *loc) {
    uint8_t *buf = xmalloc(F.csz);
    int have_free = 0; uint64_t free_off = 0;
    uint32_t c = dircl, lastc = dircl;
    memset(loc, 0, sizeof *loc);
    while (c >= 2 && c < F.nclus + 2) {
        dread(clus_off(c), buf, F.csz);
        for (uint32_t i = 0; i < F.csz; i += 32) {
            uint8_t *e = buf + i;
            if (e[0] == 0) { if (!have_free) { have_free = 1; free_off = clus_off(c) + i; } goto done; }
            if (e[0] == 0xE5) { if (!have_free) { have_free = 1; free_off = clus_off(c) + i; } continue; }
            if (e[11] == 0x0F) continue;
            if (!memcmp(e, name, 11)) { loc->found = 1; loc->off = clus_off(c) + i; memcpy(loc->ent, e, 32); free(buf); return; }
        }
        lastc = c;
        if (F.fat[c] >= FAT_EOC) break;
        c = F.fat[c];
    }
done:
    if (!have_free) { /* directory full: append a zeroed cluster */
        uint32_t n = fat_alloc(1);
        dzero(clus_off(n), F.csz);
        F.fat[lastc] = n; fat_dirty(lastc);
        fat_flush();
        free_off = clus_off(n);
    }
    loc->off = free_off;
    free(buf);
}
static void ent_make(uint8_t *e, const char name[11], uint8_t attr, uint32_t cl, uint32_t size) {
    uint16_t d, t; dos_stamp(&d, &t);
    memset(e, 0, 32); memcpy(e, name, 11); e[11] = attr;
    le16(e + 14, t); le16(e + 16, d); le16(e + 18, d); le16(e + 22, t); le16(e + 24, d);
    le16(e + 20, cl >> 16); le16(e + 26, cl & 0xFFFF); le32(e + 28, size);
}
static uint32_t ent_cl(const uint8_t *e) { return rd16(e + 20) << 16 | rd16(e + 26); }

static uint32_t fat_mkdir(uint32_t parent, const char *name) {
    char n11[11]; to83(name, n11);
    struct dloc loc; dir_find(parent, n11, &loc);
    if (loc.found) return ent_cl(loc.ent);
    uint32_t c = fat_alloc(1);
    uint8_t *z = xcalloc(F.csz);
    ent_make(z, ".          ", 0x10, c, 0);
    ent_make(z + 32, "..         ", 0x10, parent == F.rootcl ? 0 : parent, 0);
    dwrite(clus_off(c), z, F.csz);
    free(z);
    fat_flush();
    uint8_t e[32]; ent_make(e, n11, 0x10, c, 0);
    dwrite(loc.off, e, 32);
    return c;
}
/* resolve "a/b/file" -> directory cluster of the parent (creating directories when `create`), leaf name in *leaf; 0 if missing */
static uint32_t fat_parent(const char *path, int create, char *leaf) {
    char tmp[256]; snprintf(tmp, sizeof tmp, "%s", path);
    uint32_t cur = F.rootcl;
    char *p = tmp, *s;
    while ((s = strchr(p, '/'))) {
        *s = 0;
        if (create) cur = fat_mkdir(cur, p);
        else { char n11[11]; struct dloc l; to83(p, n11); dir_find(cur, n11, &l); if (!l.found) return 0; cur = ent_cl(l.ent); }
        p = s + 1;
    }
    strcpy(leaf, p);
    return cur;
}
static void fat_put(const char *path, const void *data, size_t len) {
    char leaf[64], n11[11];
    uint32_t dir = fat_parent(path, 1, leaf);
    to83(leaf, n11);
    uint32_t first = 0;
    if (len) { first = fat_alloc((uint32_t)((len + F.csz - 1) / F.csz)); fat_write_data(first, data, len); }
    fat_flush(); /* data and allocation are on disk before the directory entry points at them */
    struct dloc loc; dir_find(dir, n11, &loc);
    uint32_t old = loc.found ? ent_cl(loc.ent) : 0;
    uint8_t e[32]; ent_make(e, n11, 0x20, first, (uint32_t)len);
    dwrite(loc.off, e, 32);
    if (old) { fat_free_chain(old); fat_flush(); }
}
static int fat_get(const char *path, blob *out) {
    char leaf[64], n11[11];
    uint32_t dir = fat_parent(path, 0, leaf);
    if (!dir) return 0;
    to83(leaf, n11);
    struct dloc loc; dir_find(dir, n11, &loc);
    if (!loc.found) return 0;
    uint32_t sz = rd32(loc.ent + 28), c = ent_cl(loc.ent);
    out->p = xmalloc((size_t)sz + 1); out->n = sz;
    size_t got = 0;
    uint8_t *cb = xmalloc(F.csz);
    while (got < sz && c >= 2 && c < F.nclus + 2) {
        dread(clus_off(c), cb, F.csz);
        size_t n = sz - got < F.csz ? sz - got : F.csz;
        memcpy(out->p + got, cb, n); got += n;
        c = F.fat[c] >= FAT_EOC ? 0 : F.fat[c];
    }
    free(cb);
    out->p[sz] = 0;
    return 1;
}

/* ------------------------------------------------------------------ packs */
struct pack { char name[48]; char req[24][48]; int nreq; int selected; int need; blob tar; };
struct psel { char name[48]; char desc[96]; };
struct packs { struct pack p[128]; int np; struct psel sel[32]; int nsel; };
#define pk (*pkp)

static void packs_load(blob payload, struct packs *k) {
    memset(k, 0, sizeof *k);
    blob idx;
    if (!tar_find(payload, "packs/index", &idx)) return;
    char *text = xmalloc(idx.n + 1); memcpy(text, idx.p, idx.n); text[idx.n] = 0;
    for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n")) {
        char *tok[32]; int nt = 0;
        char *save = NULL;
        char *copy = strdup(line);
        if (!strncmp(copy, "select ", 7)) {
            char *n = strtok_r(copy + 7, " \t", &save);
            if (n && k->nsel < 32) {
                snprintf(k->sel[k->nsel].name, 48, "%s", n);
                char *rest = save ? save : "";
                while (*rest == ' ') rest++;
                snprintf(k->sel[k->nsel].desc, 96, "%s", rest);
                k->nsel++;
            }
        } else if (!strncmp(copy, "pack ", 5) && k->np < 128) {
            for (char *t = strtok_r(copy + 5, " \t", &save); t && nt < 32; t = strtok_r(NULL, " \t", &save)) tok[nt++] = t;
            if (nt) {
                struct pack *p = &k->p[k->np++];
                snprintf(p->name, 48, "%s", tok[0]);
                for (int i = 1; i < nt && p->nreq < 24; i++) snprintf(p->req[p->nreq++], 48, "%s", tok[i]);
                char fn[96]; snprintf(fn, sizeof fn, "packs/%s.tar", p->name);
                if (!tar_find(payload, fn, &p->tar)) p->tar.n = 0;
            }
        }
        free(copy);
    }
    free(text);
}
static struct pack *pack_by_name(struct packs *k, const char *n) { for (int i = 0; i < k->np; i++) if (!strcmp(k->p[i].name, n)) return &k->p[i]; return NULL; }
static void pack_need(struct packs *k, const char *n) {
    struct pack *p = pack_by_name(k, n);
    if (!p || p->need) return;
    p->need = 1;
    for (int i = 0; i < p->nreq; i++) pack_need(k, p->req[i]);
}

/* append a small regular file to a tar being built */
static void ob_file(struct obuf *o, const char *name, const char *data) {
    uint8_t h[512]; memset(h, 0, sizeof h);
    size_t n = strlen(data);
    snprintf((char *)h, 100, "%s", name);
    snprintf((char *)h + 100, 8, "%07o", 0644); snprintf((char *)h + 108, 8, "%07o", 0); snprintf((char *)h + 116, 8, "%07o", 0);
    snprintf((char *)h + 124, 12, "%011o", (unsigned)n); snprintf((char *)h + 136, 12, "%011o", 0);
    memset(h + 148, ' ', 8); h[156] = '0'; memcpy(h + 257, "ustar", 5); memcpy(h + 263, "00", 2);
    unsigned sum = 0; for (int i = 0; i < 512; i++) sum += h[i];
    snprintf((char *)h + 148, 7, "%06o", sum); h[154] = 0; h[155] = ' ';
    ob_add(o, h, 512); ob_add(o, data, n);
    static const uint8_t z[512]; if (n % 512) ob_add(o, z, 512 - n % 512);
}

/* base initrd (+ packs) -> new initrd tar.  root_mib: size of the install partition; the kernel shows it as the size of / (0 = default) */
static blob build_initrd(blob base, int strip_installer, struct packs *k, uint64_t root_mib) {
    struct obuf o = {0};
    struct nameset pfiles = {0}, pdirs = {0}, bdirs = {0};
    /* the live image already has every package unpacked: drop the files of ALL packs from the base, then add back the selected ones */
    for (int i = 0; i < k->np; i++) if (k->p[i].tar.n) tar_names(k->p[i].tar, &pfiles, &pdirs);
    tar_copy(&o, base, strip_installer ? LIVE_DIR_PREFIX : NULL, &pfiles, NULL, &bdirs);
    for (int i = 0; i < k->np; i++) if (k->p[i].need && k->p[i].tar.n) tar_copy(&o, k->p[i].tar, NULL, NULL, &bdirs, &bdirs);
    if (root_mib) { char t[24]; snprintf(t, sizeof t, "%llu\n", (unsigned long long)root_mib); ob_file(&o, "etc/tk.rootsize", t); }
    ob_end(&o);
    blob b = {o.p, o.n};
    return b;
}

/* ------------------------------------------------------------------ bootloader (GRUB i386-pc into the BIOS boot partition) */
static void grub_install(uint64_t core_lba, uint64_t avail_sectors, blob boot, blob core) {
    if (boot.n < 512 || core.n < 1024) die("payload has no GRUB boot.img/core.img");
    size_t nsec = (core.n + 511) / 512;
    if (nsec > avail_sectors) die("GRUB core.img (%zu sectors) does not fit the BIOS boot partition", nsec);
    uint8_t *c = xcalloc(nsec * 512);
    memcpy(c, core.p, core.n);
    /* diskboot.img blocklist (last 12 bytes of core.img's first sector): start LBA of the rest, sector count, load segment */
    le64(c + 500, core_lba + 1);
    le16(c + 508, (uint32_t)(nsec - 1));
    le16(c + 510, 0x820);
    dwrite(core_lba * 512, c, nsec * 512);
    free(c);
    uint8_t mbr[512];
    dread(0, mbr, 512);
    memcpy(mbr, boot.p, 440);
    le64(mbr + 0x5C, core_lba);              /* boot.img: sector of core.img */
    dwrite(0, mbr, 512);
}

/* ------------------------------------------------------------------ high level */
struct payload { blob raw; blob initrd; char version[32], variant[64]; blob efi, kernel, bootimg, coreimg; int live; };

static void kv(const char *text, const char *key, char *out, size_t n) {
    size_t kl = strlen(key); out[0] = 0;
    for (const char *p = text; p && *p;) {
        if (!strncmp(p, key, kl) && p[kl] == '=') { size_t i = 0; for (const char *q = p + kl + 1; *q && *q != '\n' && i < n - 1; q++) out[i++] = *q; out[i] = 0; return; }
        p = strchr(p, '\n'); if (p) p++;
    }
}
static void payload_load(struct payload *pl, const char *file) {
    memset(pl, 0, sizeof *pl);
    pl->live = !file;
    pl->raw = slurp(file ? file : LIVE_PAYLOAD);
    blob v;
    if (!tar_find(pl->raw, "VERSION", &v)) die("%s is not a TinyKuznixOS payload (no VERSION)", file ? file : LIVE_PAYLOAD);
    char *t = xmalloc(v.n + 1); memcpy(t, v.p, v.n); t[v.n] = 0;
    kv(t, "version", pl->version, sizeof pl->version); kv(t, "variant", pl->variant, sizeof pl->variant);
    free(t);
    if (!tar_find(pl->raw, "BOOTX64.EFI", &pl->efi) || !tar_find(pl->raw, "tkkernel.bin", &pl->kernel)) die("payload is missing the kernel files");
    tar_find(pl->raw, "boot.img", &pl->bootimg); tar_find(pl->raw, "core.img", &pl->coreimg);
    if (tar_find(pl->raw, "initrd.tar", &pl->initrd)) return;
    if (!pl->live) die("payload has no initrd.tar");
    int fd = open("/dev/initrd", O_RDONLY);                    /* live: the initrd the kernel booted from */
    if (fd < 0) die("cannot read /dev/initrd: %s", strerror(errno));
    off_t sz = lseek(fd, 0, SEEK_END); lseek(fd, 0, SEEK_SET);
    pl->initrd.p = xmalloc((size_t)sz); pl->initrd.n = 0;
    while (pl->initrd.n < (size_t)sz) { ssize_t r = read(fd, pl->initrd.p + pl->initrd.n, (size_t)sz - pl->initrd.n); if (r <= 0) die("read /dev/initrd failed"); pl->initrd.n += (size_t)r; }
    close(fd);
}

static void write_esp_files(struct payload *pl, blob initrd, int with_grub, const char *packs_csv, uint64_t root_mib) {
    printf("  writing kernel (UEFI) ...\n"); fat_put("EFI/BOOT/BOOTX64.EFI", pl->efi.p, pl->efi.n);
    printf("  writing kernel (BIOS) ...\n"); fat_put("tkkernel.bin", pl->kernel.p, pl->kernel.n);
    printf("  writing initrd (%zu KiB) ...\n", initrd.n / 1024); fat_put("initrd.tar", initrd.p, initrd.n);
    if (with_grub) {
        char cfg[512];
        snprintf(cfg, sizeof cfg, "set timeout=0\nset default=0\nset gfxmode=1280x800x32,1024x768x32,auto\nset gfxpayload=keep\ninsmod all_video\n"
                 "menuentry \"TinyKuznixOS %s\" {\n    multiboot2 /tkkernel.bin\n    module2 /initrd.tar initrd\n    boot\n}\n", pl->version);
        fat_put("boot/grub/grub.cfg", cfg, strlen(cfg));
    }
    char meta[512];
    int n = snprintf(meta, sizeof meta, "version=%s\nvariant=%s\npacks=%s\nrootsize=%llu\n", pl->version, pl->variant, packs_csv ? packs_csv : "", (unsigned long long)root_mib);
    fat_put("tkinst.cfg", meta, (size_t)n);
}

static int ask(const char *prompt, char *buf, size_t n) {
    printf("%s", prompt); fflush(stdout);
    if (!fgets(buf, (int)n, stdin)) return 0;
    buf[strcspn(buf, "\r\n")] = 0;
    return 1;
}
static void human(uint64_t b, char *o, size_t n) {
    if (b >= 1ull << 30) snprintf(o, n, "%.1f GiB", (double)b / (1ull << 30)); else snprintf(o, n, "%llu MiB", (unsigned long long)(b >> 20));
}

static int do_install(int argc, char **argv) {
    const char *disk = NULL, *packs_arg = NULL, *payload_file = NULL;
    int yes = 0, no_bios = 0, opt_keep = 0, opt_erase = 0; uint64_t esp_mb = 0 /* 0 = the whole disk */, size_mb = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--disk") && i + 1 < argc) disk = argv[++i];
        else if (!strcmp(argv[i], "--packs") && i + 1 < argc) packs_arg = argv[++i];
        else if (!strcmp(argv[i], "--payload") && i + 1 < argc) payload_file = argv[++i];
        else if (!strcmp(argv[i], "--esp-mb") && i + 1 < argc) esp_mb = (uint64_t)atoll(argv[++i]);
        else if (!strcmp(argv[i], "--no-bios")) no_bios = 1;
        else if (!strcmp(argv[i], "--keep")) opt_keep = 1;
        else if (!strcmp(argv[i], "--erase")) opt_erase = 1;
        else if (!strcmp(argv[i], "--size-mb") && i + 1 < argc) size_mb = (uint64_t)atoll(argv[++i]);
        else if (!strcmp(argv[i], "--yes") || !strcmp(argv[i], "-y")) yes = 1;
        else { fprintf(stderr, "usage: tkinstall [--disk DEV] [--keep [--size-mb N] | --erase] [--packs a,b|all|none] [--esp-mb N] [--no-bios] [--payload FILE] [--yes]\n  --keep   install alongside the existing systems in free space (UEFI multi-boot, other partitions untouched)\n  --erase  wipe the whole disk (default with --yes)\n"); return 2; }
    }
    struct payload pl; payload_load(&pl, payload_file);
    printf("\n\033[1;36mTinyKuznixOS %s installer\033[0m  (%s)\n\n", pl.version, pl.variant);

    struct disk disks[16]; int nd = list_disks(disks, 16);
    if (!nd) die("no disk found (supported: virtio-blk, AHCI/SATA, NVMe)");
    char in[128];
    if (!disk) {
        printf("Disks:\n");
        for (int i = 0; i < nd; i++) { char h[32]; human(disks[i].bytes, h, sizeof h); printf("  %d) %-10s %s\n", i + 1, disks[i].name, h); }
        if (!ask("\nInstall to which disk? (number, q = quit): ", in, sizeof in) || in[0] == 'q') return 1;
        int k = atoi(in);
        if (k < 1 || k > nd) die("invalid choice");
        disk = disks[k - 1].name;
    }
    dopen(disk);
    if (dsize < 40ull << 20) die("/dev/%s is too small (%llu MiB); need at least 40 MiB", disk, (unsigned long long)(dsize >> 20));

    struct packs *pkp = xcalloc(sizeof *pkp); packs_load(pl.raw, &pk);
    char chosen[256] = "";
    if (pk.nsel) {
        if (!packs_arg) {
            printf("\nOptional Alpine packages (installed into the system image):\n");
            for (int i = 0; i < pk.nsel; i++) printf("  %d) %-12s %s\n", i + 1, pk.sel[i].name, pk.sel[i].desc);
            if (!yes) { if (!ask("Packages to install (numbers separated by spaces, a = all, Enter = none): ", in, sizeof in)) in[0] = 0; } else strcpy(in, "");
            if (in[0] == 'a') { for (int i = 0; i < pk.nsel; i++) { strcat(chosen, chosen[0] ? "," : ""); strcat(chosen, pk.sel[i].name); } }
            else for (char *t = strtok(in, " ,"); t; t = strtok(NULL, " ,")) { int k = atoi(t); if (k >= 1 && k <= pk.nsel) { strcat(chosen, chosen[0] ? "," : ""); strcat(chosen, pk.sel[k - 1].name); } }
        } else if (!strcmp(packs_arg, "all")) { for (int i = 0; i < pk.nsel; i++) { strcat(chosen, chosen[0] ? "," : ""); strcat(chosen, pk.sel[i].name); } }
        else if (strcmp(packs_arg, "none")) snprintf(chosen, sizeof chosen, "%s", packs_arg);
    } else if (packs_arg && strcmp(packs_arg, "none")) fprintf(stderr, "note: this image carries no optional packages\n");
    { char cp[256]; snprintf(cp, sizeof cp, "%s", chosen);
      for (char *t = strtok(cp, ","); t; t = strtok(NULL, ",")) { if (!pack_by_name(&pk, t)) die("unknown package '%s'", t); pack_need(&pk, t); } }


    /* ---- install mode: erase the disk, or install alongside existing systems in the free space ---- */
    {
        struct gpart ex[130]; int nex = 0; uint64_t uf = 0, ul = 0;
        int gpt_ok = !opt_erase && gpt_read(ex, &nex, &uf, &ul);
        int mode = 0, edit = 0;
        if (!opt_erase && !gpt_ok && mbr_has_partitions()) {
            if (opt_keep) die("/dev/%s uses MBR partitioning; installing alongside is only supported on GPT disks (UEFI). Use --erase", disk);
            printf("\nNote: /dev/%s has an MBR partition table - alongside installs need GPT, so the whole disk will be erased.\n", disk);
        }
        if (gpt_ok && nex > 0) {
            if (opt_keep) mode = 1;
            else if (!yes) {
                struct gap g0[16]; int n0 = find_gaps(ex, nex, uf, ul, g0, 16);
                printf("\n/dev/%s already contains:\n", disk); show_table(ex, nex, g0, n0);
                printf("How should TinyKuznixOS be installed?\n  1) Alongside the existing systems, in free space%s (multi-boot, nothing else is touched)\n  2) Partition editor first (delete partitions to make room), then install alongside\n  3) Erase the whole disk\n", n0 ? "" : " - none large enough yet, use 2");
                if (!ask("Choice [1]: ", in, sizeof in)) return 1;
                mode = in[0] == '3' ? 0 : 1; edit = in[0] == '2';
            }
        } else if (opt_keep && !gpt_ok) die("/dev/%s has no usable GPT (need the standard layout); use --erase", disk);
        if (mode == 1) {
            while (edit) {
                struct gap g0[16]; int n0 = find_gaps(ex, nex, uf, ul, g0, 16);
                show_table(ex, nex, g0, n0);
                if (!ask("Delete which partition number? (Enter = done): ", in, sizeof in) || !in[0]) break;
                int num = atoi(in), idx = -1;
                for (int i = 0; i < nex; i++) if (ex[i].slot + 1 == num) idx = i;
                if (idx < 0) { printf("no such partition\n"); continue; }
                char c[16]; snprintf(in, sizeof in, "Delete partition %d (%s, %s)? Its data is lost when the table is written. Type yes: ", num, ptype(ex[idx].type), ex[idx].name);
                if (ask(in, c, sizeof c) && !strcmp(c, "yes")) { memmove(&ex[idx], &ex[idx + 1], sizeof *ex * (size_t)(nex - idx - 1)); nex--; }
            }
            struct gap gs[16]; int ng = find_gaps(ex, nex, uf, ul, gs, 16);
            if (!ng) die("no free space of at least 40 MiB on /dev/%s - run again and choose the partition editor to delete a partition", disk);
            show_table(ex, nex, gs, ng);
            int gi = 0;
            for (int i = 1; i < ng; i++) if (gs[i].last - gs[i].first > gs[gi].last - gs[gi].first) gi = i;
            if (!yes && ng > 1) { snprintf(in, sizeof in, "Use which free space? [%c]: ", 'A' + gi); char c[16]; if (ask(in, c, sizeof c) && c[0] >= 'A' && c[0] < 'A' + ng) gi = c[0] - 'A'; else if (c[0] >= 'a' && c[0] < 'a' + ng) gi = c[0] - 'a'; }
            uint64_t mib = (1u << 20) / dssz, gsz = (gs[gi].last - gs[gi].first + 1) / mib; /* MiB */
            uint64_t def = gsz > 16384 ? 16384 : gsz, sz = size_mb ? size_mb : def;
            if (!size_mb && !yes) {
                snprintf(in, sizeof in, "Size for TinyKuznixOS in MiB (40..%llu, Enter = %llu): ", (unsigned long long)gsz, (unsigned long long)def);
                char c[32]; if (ask(in, c, sizeof c) && c[0]) sz = (uint64_t)atoll(c);
            }
            if (sz < 40 || sz > gsz) die("size must be between 40 and %llu MiB", (unsigned long long)gsz);
            int slot = -1;
            for (int sl = 0; sl < 128 && slot < 0; sl++) { int used = 0; for (int i = 0; i < nex; i++) if (ex[i].slot == sl) used = 1; if (!used) slot = sl; }
            if (slot < 0) die("the partition table is full");
            struct gpart *np_ = &ex[nex++]; memset(np_, 0, sizeof *np_);
            memcpy(np_->type, GUID_ESP, 16); put_guid_v4(np_->guid);
            np_->first = gs[gi].first; np_->last = np_->first + sz * mib - 1; np_->fixed = 1; np_->slot = slot; strcpy(np_->name, ESP_NAME);
            if (!yes) {
                char hs[32]; human(sz << 20, hs, sizeof hs);
                printf("\nA new %s partition (no. %d) for TinyKuznixOS will be created in free space %c; all other partitions stay as they are.\n", hs, slot + 1, 'A' + gi);
                char c[16]; if (!ask("Type yes to continue: ", c, sizeof c) || strcmp(c, "yes")) { printf("Aborted.\n"); return 1; }
            }
            write_mbr = 0;
            printf("\nWriting partition table ...\n");
            gpt_write(ex, nex);
            printf("Formatting partition %d (FAT32) ...\n", slot + 1);
            fat_mkfs(np_->first, np_->last - np_->first + 1, "TKESP");
            blob initrd = build_initrd(pl.initrd, pl.live, &pk, sz);
            printf("Installing files:\n");
            write_esp_files(&pl, initrd, 0, chosen, sz);
            fsync(dfd); close(dfd);
            printf("\n\033[1;32mTinyKuznixOS %s is installed alongside the existing systems on /dev/%s (partition %d).\033[0m\n"
                   "Boot it from the firmware boot menu (usually F12/Esc: the disk's entry for partition %d). The other systems and their\n"
                   "boot loaders were not changed; to get a permanent entry run 'efibootmgr' from another system or add it in the firmware setup.\n", pl.version, disk, slot + 1, slot + 1);
            return 0;
        }
    }
    char h[32]; human(dsize, h, sizeof h);
    if (!yes) {
        printf("\n\033[1;31mALL DATA ON /dev/%s (%s) WILL BE ERASED.\033[0m\n", disk, h);
        snprintf(in, sizeof in, "Type the disk name (%s) to confirm: ", disk);
        char c[128]; if (!ask(in, c, sizeof c) || strcmp(c, disk)) { printf("Aborted.\n"); return 1; }
    }

    uint32_t mib = (uint32_t)((1u << 20) / dssz);
    uint64_t last = dsize / dssz - 1, esp_first = 2ull * mib;
    uint64_t esp_last = last - 16384 / dssz - 1;
    if (esp_mb && esp_last - esp_first + 1 > esp_mb * mib) esp_last = esp_first + esp_mb * mib - 1;
    if (esp_last - esp_first + 1 > 0xFFFFFFF0ull) esp_last = esp_first + 0xFFFFFFF0ull - 1; /* FAT32 counts sectors in 32 bits */
    struct gpart parts[2]; memset(parts, 0, sizeof parts);
    int want_bios = !no_bios && dssz == 512 && pl.bootimg.n && pl.coreimg.n;
    if (!no_bios && !want_bios) printf("note: legacy BIOS boot is not set up (%s)\n", dssz != 512 ? "disk does not use 512-byte sectors" : "payload has no GRUB images");
    int np = 0;
    if (want_bios) {
        memcpy(parts[np].type, GUID_BIOS, 16); put_guid_v4(parts[np].guid);
        parts[np].first = mib; parts[np].last = 2ull * mib - 1; strcpy(parts[np].name, "BIOS boot"); np++;
    }
    memcpy(parts[np].type, GUID_ESP, 16); put_guid_v4(parts[np].guid);
    parts[np].first = esp_first; parts[np].last = esp_last; strcpy(parts[np].name, ESP_NAME); np++;

    printf("\nPartitioning /dev/%s ...\n", disk);
    dzero(0, 2ull * mib * dssz > (1ull << 20) ? 1ull << 20 : 2ull * mib * dssz); /* wipe stale boot code and signatures */
    gpt_write(parts, np);
    printf("Formatting EFI system partition (FAT32) ...\n");
    fat_mkfs(esp_first, esp_last - esp_first + 1, "TKESP");
    uint64_t root_mib = (esp_last - esp_first + 1) * dssz >> 20;
    blob initrd = build_initrd(pl.initrd, pl.live, &pk, root_mib);
    printf("Installing files (the root filesystem is the whole %llu MiB partition):\n", (unsigned long long)root_mib);
    write_esp_files(&pl, initrd, want_bios, chosen, root_mib);
    if (want_bios) { printf("  installing GRUB for legacy BIOS ...\n"); grub_install(mib, mib, pl.bootimg, pl.coreimg); }
    fsync(dfd);
    close(dfd);
    printf("\n\033[1;32mTinyKuznixOS %s is installed on /dev/%s%s%s.\033[0m\nRemove the installation medium and reboot ('reboot').\n",
           pl.version, disk, chosen[0] ? " with packages: " : "", chosen);
    return 0;
}

/* ------------------------------------------------------------------ updater */
/* "0.2.0.beta4" < "0.2.0" (a .betaN / .rcN suffix sorts before the release); betas compare by N */
static int vercmp(const char *a, const char *b) {
    const char *pa = strstr(a, ".beta"), *pb = strstr(b, ".beta");
    if (pa || pb) {
        char ca[32], cb[32]; snprintf(ca, sizeof ca, "%.*s", pa ? (int)(pa - a) : (int)strlen(a), a); snprintf(cb, sizeof cb, "%.*s", pb ? (int)(pb - b) : (int)strlen(b), b);
        int c = vercmp(ca, cb);
        if (c) return c;
        if (!pa) return 1;
        if (!pb) return -1;
        long x = atol(pa + 5), y = atol(pb + 5);
        return x < y ? -1 : x > y;
    }
    for (;;) {
        long x = strtol(a, (char **)&a, 10), y = strtol(b, (char **)&b, 10);
        if (x != y) return x < y ? -1 : 1;
        if (*a == '.') a++; else if (*b != '.') return 0;
        if (*b == '.') b++;
        if (!*a && !*b) return 0;
    }
}
#ifdef HAVE_TLS
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <netdb.h>
#include <sys/socket.h>
#endif
#define CA_BUNDLE "/etc/ssl/certs/ca-certificates.crt"
#ifdef HAVE_TLS
/* Native HTTP/HTTPS GET (HTTP/1.1 + Connection: close; chunked bodies are decoded). https verifies the certificate chain against CA_BUNDLE and the host name;
 * there is deliberately no way to turn verification off. Follows up to 5 redirects. */
/* decode a Transfer-Encoding: chunked body stored in FILE, in place */
static int dechunk(const char *file) {
    FILE *f = fopen(file, "rb"); if (!f) return -1;
    fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);
    unsigned char *b = malloc(n + 1), *o; if (!b) { fclose(f); return -1; }
    if (fread(b, 1, n, f) != (size_t)n) { fclose(f); free(b); return -1; } fclose(f);
    o = b; long i = 0, w = 0;
    while (i < n) {
        char *end; unsigned long sz = strtoul((char *)b + i, &end, 16);
        while (i < n && b[i] != '\n') i++;
        i++;
        if (!sz) break;
        if (i + (long)sz > n) { free(o); return -1; }
        memmove(o + w, b + i, sz); w += sz; i += sz + 2; (void)end;
    }
    f = fopen(file, "wb"); if (!f) { free(o); return -1; }
    fwrite(o, 1, w, f); fclose(f); free(o); return 0;
}
static int http_get(const char *url, const char *out, int depth) {
    char host[256], path[1024], port[8]; int tls;
    if (depth > 5) { fprintf(stderr, "too many redirects\n"); return -1; }
    if (!strncmp(url, "https://", 8)) { tls = 1; url += 8; strcpy(port, "443"); }
    else if (!strncmp(url, "http://", 7)) { tls = 0; url += 7; strcpy(port, "80"); }
    else { fprintf(stderr, "unsupported URL scheme: %s\n", url); return -1; }
    const char *sl = strchr(url, '/'); size_t hl = sl ? (size_t)(sl - url) : strlen(url);
    if (!hl || hl >= sizeof host) return -1;
    memcpy(host, url, hl); host[hl] = 0;
    snprintf(path, sizeof path, "%s", sl ? sl : "/");
    char *c = strrchr(host, ':'); if (c && !strchr(c, ']')) { *c = 0; snprintf(port, sizeof port, "%s", c + 1); }
    struct addrinfo hint = {0}, *ai = NULL; hint.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hint, &ai)) { fprintf(stderr, "cannot resolve %s\n", host); return -1; }
    int fd = -1;
    for (struct addrinfo *r = ai; r; r = r->ai_next) {
        fd = socket(r->ai_family, r->ai_socktype, r->ai_protocol); if (fd < 0) continue;
        if (!connect(fd, r->ai_addr, r->ai_addrlen)) break;
        close(fd); fd = -1;
    }
    freeaddrinfo(ai);
    if (fd < 0) { fprintf(stderr, "cannot connect to %s:%s\n", host, port); return -1; }
    SSL_CTX *ctx = NULL; SSL *ssl = NULL;
    if (tls) {
        ctx = SSL_CTX_new(TLS_client_method());
        SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
        if (SSL_CTX_load_verify_locations(ctx, CA_BUNDLE, NULL) != 1) { fprintf(stderr, "cannot load the CA bundle %s\n", CA_BUNDLE); close(fd); return -1; }
        ssl = SSL_new(ctx); SSL_set_fd(ssl, fd);
        SSL_set_tlsext_host_name(ssl, host);
        if (SSL_set1_host(ssl, host) != 1 || SSL_connect(ssl) != 1) {
            long vr = SSL_get_verify_result(ssl);
            fprintf(stderr, "TLS failed for %s: %s%s\n", host, vr != X509_V_OK ? X509_verify_cert_error_string(vr) : "handshake error",
                    vr == X509_V_ERR_CERT_NOT_YET_VALID ? " (is the clock set correctly?)" : "");
            SSL_free(ssl); SSL_CTX_free(ctx); close(fd); return -1;
        }
    }
    char req[1600]; int rl = snprintf(req, sizeof req, "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: tkupdate/" VERSION_STR "\r\nConnection: close\r\n\r\n", path, host);
    int ok = (tls ? SSL_write(ssl, req, rl) : (int)write(fd, req, rl)) == rl;
    FILE *o = ok ? fopen(out, "wb") : NULL;
    int chunked = 0;
    int rc = -1, hdr = 1, status = 0, hn = 0; char h[8192]; char loc[1024] = "";
    char buf[16384];
    while (o) {
        int n = tls ? SSL_read(ssl, buf, sizeof buf) : (int)read(fd, buf, sizeof buf);
        if (n <= 0) { rc = hdr ? -1 : 0; break; }
        if (!hdr) { fwrite(buf, 1, n, o); continue; }
        if (hn + n >= (int)sizeof h) { rc = -1; break; }
        memcpy(h + hn, buf, n); hn += n; h[hn] = 0;
        char *e = strstr(h, "\r\n\r\n"); if (!e) continue;
        hdr = 0; status = atoi(h + 9);
        char *l = strcasestr(h, "\nlocation:");
        if (l) { l += 10; while (*l == ' ') l++; size_t k = strcspn(l, "\r\n"); if (k < sizeof loc) { memcpy(loc, l, k); loc[k] = 0; } }
        { char sv = *e; *e = 0; chunked = strcasestr(h, "\ntransfer-encoding: chunked") != NULL; *e = sv; }
        if (status == 200) fwrite(e + 4, 1, hn - (e + 4 - h), o);
        else { rc = -2; break; }
    }
    if (o) fclose(o);
    if (rc == 0 && chunked && status == 200 && dechunk(out)) rc = -1;
    if (ssl) { SSL_shutdown(ssl); SSL_free(ssl); SSL_CTX_free(ctx); }
    close(fd);
    if (rc == -2) {
        if (status >= 301 && status <= 308 && loc[0]) {
            char nu[1100];
            if (loc[0] == '/') snprintf(nu, sizeof nu, "%s://%s%s", tls ? "https" : "http", host, loc); else snprintf(nu, sizeof nu, "%s", loc);
            return http_get(nu, out, depth + 1);
        }
        fprintf(stderr, "HTTP status %d\n", status); return -1;
    }
    return rc;
}
static int fetch(const char *url, const char *out) { return http_get(url, out, 0); }
#else
static int fetch(const char *url, const char *out) {
    if (!strncmp(url, "https://", 8)) { fprintf(stderr, "this tkinstall was built without TLS support (run 'make build-deps' first); use http://\n"); return -1; }
    pid_t p = fork();
    if (p == 0) { execlp("wget", "wget", "-q", "-O", out, url, (char *)NULL); _exit(127); }
    int st = 0; waitpid(p, &st, 0);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : -1;
}
#endif
static void read_file_kv(const char *path, const char *key, char *out, size_t n) {
    out[0] = 0;
    FILE *f = fopen(path, "r"); if (!f) return;
    char b[2048]; size_t r = fread(b, 1, sizeof b - 1, f); b[r] = 0; fclose(f);
    kv(b, key, out, n);
}

static int do_update(int argc, char **argv) {
    const char *url = NULL, *file = NULL, *disk = NULL;
    int check = 0, yes = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--check")) check = 1;
        else if (!strcmp(argv[i], "--url") && i + 1 < argc) url = argv[++i];
        else if (!strcmp(argv[i], "--file") && i + 1 < argc) file = argv[++i];
        else if (!strcmp(argv[i], "--disk") && i + 1 < argc) disk = argv[++i];
        else if (!strcmp(argv[i], "--yes") || !strcmp(argv[i], "-y")) yes = 1;
        else { fprintf(stderr, "usage: tkupdate [--check] [--url http(s)://host/dir] [--file PAYLOAD] [--disk DEV] [--yes]\n"); return 2; }
    }
    char cur[32] = VERSION_STR, variant[64] = "", cfgurl[256] = "";
    read_file_kv("/etc/tk-release", "variant", variant, sizeof variant);
    read_file_kv("/etc/tkupdate.conf", "url", cfgurl, sizeof cfgurl);
    if (!url && cfgurl[0]) url = cfgurl;
    printf("TinyKuznixOS %s (%s)\n", cur, variant[0] ? variant : "unknown variant");

    const char *payload_path = file;
    char tmp[128] = "/tmp/tkupdate.payload";
    if (!file) {
        if (!url) die("no update source: pass --url http(s)://HOST/DIR (a directory with <variant>.latest and the payload), or --file PAYLOAD,\nor put 'url=https://...' into /etc/tkupdate.conf.");
        if (!variant[0]) die("unknown image variant (/etc/tk-release missing)");
        char u[512], mf[128] = "/tmp/tkupdate.latest";
        snprintf(u, sizeof u, "%s/%s.latest", url, variant);
        printf("Checking %s ...\n", u);
        if (fetch(u, mf)) die("could not download %s", u);
        char mver[32], mfile[128], msha[80];
        read_file_kv(mf, "version", mver, sizeof mver); read_file_kv(mf, "payload", mfile, sizeof mfile); read_file_kv(mf, "sha256", msha, sizeof msha);
        if (!mver[0] || !mfile[0] || strlen(msha) != 64) die("malformed update manifest");
        printf("Latest version: %s\n", mver);
        if (vercmp(mver, cur) <= 0) { printf("Already up to date.\n"); return 0; }
        if (check) { printf("An update is available: %s -> %s\n", cur, mver); return 10; }
        snprintf(u, sizeof u, "%s/%s", url, mfile);
        printf("Downloading %s ...\n", u);
        if (fetch(u, tmp)) die("could not download %s", u);
        blob b = slurp(tmp); char hex[65]; sha_hex(b.p, b.n, hex);
        if (strcmp(hex, msha)) die("checksum mismatch (got %s, expected %s)", hex, msha);
        printf("Checksum OK.\n");
        payload_path = tmp;
    }
    struct payload pl; payload_load(&pl, payload_path);
    if (file && check) { printf("Payload is %s (%s)\n", pl.version, vercmp(pl.version, cur) > 0 ? "newer" : "not newer"); return vercmp(pl.version, cur) > 0 ? 10 : 0; }
    if (variant[0] && pl.variant[0] && strcmp(variant, pl.variant)) die("payload is for '%s', this system is '%s'", pl.variant, variant);

    /* find the installed disk */
    struct disk disks[16]; int nd = list_disks(disks, 16), found = 0;
    uint64_t efirst = 0, ecount = 0; char fname[32] = "";
    for (int i = 0; i < nd; i++) {
        if (disk && strcmp(disk, disks[i].name)) continue;
        dopen(disks[i].name);
        uint64_t f, c;
        if (gpt_find_esp(&f, &c) && fat_open(f)) {
            blob cfg;
            if (fat_get("tkinst.cfg", &cfg)) {
                if (found == 0) { efirst = f; ecount = c; snprintf(fname, sizeof fname, "%s", disks[i].name); }
                found++;
            }
        }
        close(dfd); dfd = -1;
    }
    (void)ecount;
    if (!found) die("no TinyKuznixOS installation found on any disk%s", disk ? " (try without --disk)" : "");
    if (found > 1 && !disk) die("several installations found; choose one with --disk DEV");
    dopen(fname);
    if (!fat_open(efirst)) die("cannot open the EFI system partition on /dev/%s", fname);
    blob cfg; fat_get("tkinst.cfg", &cfg);
    char oldver[32], packs[256];
    kv((char *)cfg.p, "version", oldver, sizeof oldver); kv((char *)cfg.p, "packs", packs, sizeof packs);
    char rs[24]; kv((char *)cfg.p, "rootsize", rs, sizeof rs); uint64_t root_mib = (uint64_t)atoll(rs);
    printf("Installed: %s on /dev/%s   Update: %s\n", oldver, fname, pl.version);
    if (!yes) { char a[16]; if (!ask("Update now? [y/N] ", a, sizeof a) || (a[0] != 'y' && a[0] != 'Y')) { printf("Aborted.\n"); return 1; } }

    struct packs *pkp = xcalloc(sizeof *pkp); packs_load(pl.raw, &pk);
    { char cp[256]; snprintf(cp, sizeof cp, "%s", packs);
      for (char *t = strtok(cp, ","); t; t = strtok(NULL, ",")) { if (pack_by_name(&pk, t)) pack_need(&pk, t); else printf("note: package '%s' is not in the update and is dropped\n", t); } }
    blob initrd = build_initrd(pl.initrd, 0, &pk, root_mib);
    printf("Updating /dev/%s:\n", fname);
    write_esp_files(&pl, initrd, 0, packs, root_mib);
    fsync(dfd);
    printf("\n\033[1;32mUpdated to TinyKuznixOS %s.\033[0m Reboot to use it ('reboot').\n", pl.version);
    return 0;
}

int main(int argc, char **argv) {
    const char *me = strrchr(argv[0], '/'); me = me ? me + 1 : argv[0];
    if (!strcmp(me, "tkinstall") && argc > 1 && !strcmp(argv[1], "update")) { argv++; argc--; return do_update(argc, argv); }
    if (!strcmp(me, "tkupdate")) return do_update(argc, argv);
    return do_install(argc, argv);
}
