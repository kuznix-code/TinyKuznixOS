/* tkwall - desktop wallpaper / theme changer (desktop builds).
 *   tkwall list | set NAME | next | none | theme win11|win11dark|classic|bfdi | apply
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
static int set_theme(const char *t) {
    int v = !strcmp(t, "bfdi") ? 1 : (!strcmp(t, "win11") || !strcmp(t, "default")) ? 0 : !strcmp(t, "classic") ? 2 : !strcmp(t, "win11dark") ? 3 : -1;
    if (v < 0) { fprintf(stderr, "tkwall: theme must be win11, win11dark, classic or bfdi\n"); return 1; }
    return syscall(1010, (long)v) ? 1 : 0;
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
    if (!strcmp(c, "set") && argc > 2) return set_wall(argv[2]);
    if (!strcmp(c, "none")) return syscall(1009, 0L, 0L, (void *)0) ? 1 : 0;
    if (!strcmp(c, "theme") && argc > 2) return set_theme(argv[2]);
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
        if (!wall[0]) snprintf(wall, sizeof wall, "%s", !strncmp(theme, "win11", 5) || !strcmp(theme, "default") ? WIN11_WALL : DEFAULT_WALL);
        return strcmp(wall, "none") ? set_wall(wall) : 0;
    }
    fprintf(stderr, "usage: tkwall list | set NAME | next | none | theme win11|win11dark|classic|bfdi | apply\n");
    return 1;
}
