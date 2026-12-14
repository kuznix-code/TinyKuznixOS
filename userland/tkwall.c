/* tkwall - desktop wallpaper / theme changer (desktop builds).
 *   tkwall list | set NAME | next | none | theme default|bfdi | apply
 * Wallpapers are /usr/share/wallpapers/NAME.jpg (1920x1080 max, see tools/prepwall.py). `apply` is run by tkinit once the desktop is up:
 * it reads /etc/tkwall.conf (wallpaper=NAME, theme=default|bfdi); the default wallpaper is kuznix-banner, theme default. */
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

static int set_wall(const char *name) {
    char path[256]; snprintf(path, sizeof path, DIR_ "/%s.jpg", name);
    int w, h, ch;
    unsigned char *rgb = stbi_load(path, &w, &h, &ch, 3);
    if (!rgb) { fprintf(stderr, "tkwall: no wallpaper '%s' (try: tkwall list)\n", name); return 1; }
    if (w > 1920 || h > 1080) { stbi_image_free(rgb); fprintf(stderr, "tkwall: image larger than 1920x1080\n"); return 1; }
    uint32_t *px = malloc((size_t)w * h * 4);
    if (!px) { stbi_image_free(rgb); fprintf(stderr, "tkwall: out of memory\n"); return 1; }
    for (size_t i = 0, n = (size_t)w * h; i < n; i++) px[i] = (uint32_t)rgb[i * 3] << 16 | (uint32_t)rgb[i * 3 + 1] << 8 | rgb[i * 3 + 2];
    stbi_image_free(rgb);
    long r = syscall(1009, (long)w, (long)h, px);
    free(px);
    if (r) { fprintf(stderr, "tkwall: kernel refused (%ld) - desktop mode only?\n", r); return 1; }
    return 0;
}
static int set_theme(const char *t) {
    int v = !strcmp(t, "bfdi") ? 1 : !strcmp(t, "default") ? 0 : -1;
    if (v < 0) { fprintf(stderr, "tkwall: theme must be default or bfdi\n"); return 1; }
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
        char wall[64] = DEFAULT_WALL, theme[16] = "default", line[160];
        FILE *f = fopen("/etc/tkwall.conf", "r");
        while (f && fgets(line, sizeof line, f)) {
            line[strcspn(line, "\n")] = 0;
            if (!strncmp(line, "wallpaper=", 10)) snprintf(wall, sizeof wall, "%s", line + 10);
            else if (!strncmp(line, "theme=", 6)) snprintf(theme, sizeof theme, "%s", line + 6);
        }
        if (f) fclose(f);
        set_theme(theme);
        return strcmp(wall, "none") ? set_wall(wall) : 0;
    }
    fprintf(stderr, "usage: tkwall list | set NAME | next | none | theme default|bfdi | apply\n");
    return 1;
}
