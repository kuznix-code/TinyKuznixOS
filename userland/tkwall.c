/* tkwall - desktop wallpaper / theme changer (desktop builds).
 *   tkwall list | set NAME | next | none | theme NAME [keep] | themes | apply
 *   themes: win11 win11dark win10 win7 winxp bfdi classic tkos01 (tkos01 = the 0.1.x look: bar on top, kuznix banner)
 * Wallpapers are /usr/share/wallpapers/NAME.jpg (1920x1080 max, see tools/prepwall.py). The kernel keeps the wallpaper as RGB565 to
 * save RAM, so it is shrunk here (box filter) to at most 1280x720 first. `apply` is run by tkinit once the desktop is up: it reads
 * /etc/tkwall.conf (wallpaper=NAME, theme=...). Defaults: theme win11 with the win11-bloom wallpaper (other themes: kuznix-banner). */
#define _GNU_SOURCE
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#include "third_party/stb_image.h"
#include "themes_gen.h"
#define DIR_ "/usr/share/wallpapers"
#define DEFAULT_WALL "kuznix-banner"
#define WIN11_WALL "win11-bloom"
#define MAXW 1280
#define MAXH 720

static int set_wall(const char *name) {
    char path[256]; snprintf(path, sizeof path, DIR_ "/%s.jpg", name);
    int w, h, ch;
    unsigned char *rgb = stbi_load(path, &w, &h, &ch, 3);
    if (!rgb) { fprintf(stderr, "tkwall: no wallpaper '%s' (try: tkwall list)\n", name); return 1; }
    if (w > 1920 || h > 1080) { stbi_image_free(rgb); fprintf(stderr, "tkwall: image larger than 1920x1080\n"); return 1; }
    int tw = w, th = h;
    if (w > MAXW || h > MAXH) { /* shrink, aspect ratio kept */
        if ((long)w * MAXH > (long)h * MAXW) { tw = MAXW; th = (int)((long)h * MAXW / w); } else { th = MAXH; tw = (int)((long)w * MAXH / h); }
    }
    uint32_t *px = malloc((size_t)tw * th * 4);
    if (!px) { stbi_image_free(rgb); fprintf(stderr, "tkwall: out of memory\n"); return 1; }
    for (int y = 0; y < th; y++) {
        int y0 = (int)((long)y * h / th), y1 = (int)((long)(y + 1) * h / th); if (y1 <= y0) y1 = y0 + 1;
        for (int x = 0; x < tw; x++) {
            int x0 = (int)((long)x * w / tw), x1 = (int)((long)(x + 1) * w / tw); if (x1 <= x0) x1 = x0 + 1;
            unsigned r = 0, g = 0, b = 0, c = 0;
            for (int j = y0; j < y1; j++) for (int i = x0; i < x1; i++) { const unsigned char *q = rgb + ((size_t)j * w + i) * 3; r += q[0]; g += q[1]; b += q[2]; c++; }
            px[(size_t)y * tw + x] = (r / c) << 16 | (g / c) << 8 | (b / c);
        }
    }
    stbi_image_free(rgb);
    w = tw; h = th;
    long r = syscall(1009, (long)w, (long)h, px);
    free(px);
    if (r) { fprintf(stderr, "tkwall: kernel refused (%ld) - desktop mode only?\n", r); return 1; }
    return 0;
}
static const struct { const char *name; int id; const char *wall; } THEMES[] = {
    {"win11", 0, "win11-bloom"}, {"default", 0, "win11-bloom"}, {"bfdi", 1, "bfdi-tpot"}, {"classic", 2, "kuznix-banner"},
    {"win11dark", 3, "win11-dark"}, {"win10", 4, "win10-hero"}, {"win7", 5, "windows7"}, {"winxp", 6, "winxp-bliss"},
    {"tkos01", 7, "kuznix-banner"}, {"0.1.x", 7, "kuznix-banner"},
#define X(id, n, wall, name, desc) {id, n, wall},
    GEN_THEMES(X)
#undef X
};
static int theme_idx(const char *t) { for (unsigned i = 0; i < sizeof THEMES / sizeof *THEMES; i++) if (!strcmp(THEMES[i].name, t)) return (int)i; return -1; }
static int set_theme(const char *t) {
    int i = theme_idx(t);
    if (i < 0) { fprintf(stderr, "tkwall: unknown theme '%s' (try: tkwall themes)\n", t); return 1; }
    return syscall(1010, (long)THEMES[i].id) ? 1 : 0;
}
/* /etc/tkwall.conf keeps the choice across reboots */
static void save_conf(const char *key, const char *val) {
    char keep[512] = "", line[160];
    FILE *f = fopen("/etc/tkwall.conf", "r");
    while (f && fgets(line, sizeof line, f)) if (strncmp(line, key, strlen(key)) || line[strlen(key)] != '=') strncat(keep, line, sizeof keep - strlen(keep) - 1);
    if (f) fclose(f);
    f = fopen("/etc/tkwall.conf", "w");
    if (f) { fputs(keep, f); fprintf(f, "%s=%s\n", key, val); fclose(f); }
}
static int cmp(const void *a, const void *b) { return strcmp(*(char **)a, *(char **)b); }
static int list(char ***out) {
    DIR *d = opendir(DIR_); if (!d) return 0;
    static char *v[64]; int n = 0; struct dirent *e;
    while ((e = readdir(d)) && n < 64) {
        size_t l = strlen(e->d_name);
        if (l > 4 && !strcmp(e->d_name + l - 4, ".jpg")) { v[n] = strndup(e->d_name, l - 4); n++; }
    }
    closedir(d); qsort(v, n, sizeof *v, cmp); *out = v; return n;
}
int main(int argc, char **argv) {
    const char *c = argc > 1 ? argv[1] : "list";
    char **v; int n = list(&v);
    if (!strcmp(c, "list")) { for (int i = 0; i < n; i++) puts(v[i]); return 0; }
    if (!strcmp(c, "set") && argc > 2) { int r = set_wall(argv[2]); if (!r) save_conf("wallpaper", argv[2]); return r; }
    if (!strcmp(c, "themes")) {
        for (unsigned i = 0; i < sizeof THEMES / sizeof *THEMES; i++)
            if (strcmp(THEMES[i].name, "default") && strcmp(THEMES[i].name, "0.1.x")) puts(THEMES[i].name);
        return 0;
    }
    if (!strcmp(c, "none")) return syscall(1009, 0L, 0L, (void *)0) ? 1 : 0;
    if (!strcmp(c, "theme") && argc > 2) {
        if (set_theme(argv[2])) return 1;
        save_conf("theme", argv[2]);
        if (argc > 3 && !strcmp(argv[3], "keep")) return 0; /* keep the current wallpaper */
        int i = theme_idx(argv[2]);
        if (set_wall(THEMES[i].wall)) return 0;
        save_conf("wallpaper", THEMES[i].wall);
        return 0;
    }
    if (!strcmp(c, "next")) {
        if (!n) return 1;
        static char cur[64]; FILE *f = fopen("/run/tkwall.cur", "r"); cur[0] = 0;
        if (f) { if (fgets(cur, sizeof cur, f)) cur[strcspn(cur, "\n")] = 0; fclose(f); }
        int i = 0; for (int k = 0; k < n; k++) if (!strcmp(v[k], cur)) i = (k + 1) % n; /* not found -> first */
        if (set_wall(v[i])) return 1;
        f = fopen("/run/tkwall.cur", "w"); if (f) { fprintf(f, "%s\n", v[i]); fclose(f); }
        puts(v[i]); return 0;
    }
    if (!strcmp(c, "apply")) {
        char wall[64] = "", theme[16] = "win11", line[160];
        FILE *f = fopen("/etc/tkwall.conf", "r");
        while (f && fgets(line, sizeof line, f)) {
            line[strcspn(line, "\n")] = 0;
            if (!strncmp(line, "wallpaper=", 10)) snprintf(wall, sizeof wall, "%s", line + 10);
            else if (!strncmp(line, "theme=", 6)) snprintf(theme, sizeof theme, "%s", line + 6);
        }
        if (f) fclose(f);
        set_theme(theme);
        if (!wall[0]) { int i = theme_idx(theme); snprintf(wall, sizeof wall, "%s", i >= 0 ? THEMES[i].wall : DEFAULT_WALL); }
        return strcmp(wall, "none") ? set_wall(wall) : 0;
    }
    fprintf(stderr, "usage: tkwall list | set NAME | next | none | theme NAME [keep] | themes | apply\n");
    return 1;
}
