/* tkgui.h - tiny client library for TinyKuznixOS desktop app windows (kernel syscalls 1030-1034).
 * A window is a 0x00RRGGBB surface the program draws into and presents; the kernel composes it, moves/focuses/closes it and
 * delivers mouse + keyboard events. Closing the window with the X button also sends SIGTERM to the program. */
#pragma once
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/syscall.h>
#include "../src/core/font_data.h"

typedef struct { int id, w, h; uint32_t *px; } gwin;
struct gev { int32_t type, a, b, c; };   /* 1 mouse (x, y, buttons), 2 key (byte), 3 close, 4 wheel */
enum { GEV_MOUSE = 1, GEV_KEY = 2, GEV_CLOSE = 3, GEV_WHEEL = 4 };

#define C_BG 0xf3f3f3
#define C_SIDE 0x2b3a4a
#define C_SIDE_HI 0x3d5a78
#define C_TXT 0x1b1b1b
#define C_DIM 0x6a6a6a
#define C_ACC 0x0067c0
#define C_BTN 0xe1e6ec
#define C_BTN_HI 0xcfd8e3
#define C_OK 0x2e8b57
#define C_BAD 0xc0392b

__attribute__((unused)) static int gw_open(gwin *g, int w, int h, const char *title) {
    long id = syscall(1030, (long)w, (long)h, title);
    if (id < 0) return -1;
    long sz = syscall(1034, id);
    g->id = (int)id; g->w = (int)(sz >> 16); g->h = (int)(sz & 0xFFFF);
    g->px = malloc((size_t)g->w * g->h * 4);
    if (!g->px) return -1;
    for (int i = 0; i < g->w * g->h; i++) g->px[i] = C_BG;
    return 0;
}
static void gw_present(gwin *g) { syscall(1031, (long)g->id, g->px, 0L, (long)g->h); }
static int gw_event(gwin *g, struct gev *e) { return syscall(1032, (long)g->id, e) == 1; }
__attribute__((unused)) static void gw_close(gwin *g) { syscall(1033, (long)g->id); }
static void gw_rect(gwin *g, int x, int y, int w, int h, uint32_t c) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > g->w) w = g->w - x;
    if (y + h > g->h) h = g->h - y;
    for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) g->px[(y + j) * g->w + x + i] = c;
}
static void gw_text(gwin *g, int x, int y, const char *s, uint32_t fg) { /* transparent background */
    for (; *s; s++, x += 8) {
        unsigned char ch = (unsigned char)*s;
        if (ch < 32 || ch > 126) continue;
        const unsigned char *gl = &font8x16[(ch - 32) * 16];
        for (int j = 0; j < 16; j++) for (int i = 0; i < 8; i++)
            if ((gl[j] & (0x80 >> i)) && x + i >= 0 && x + i < g->w && y + j >= 0 && y + j < g->h) g->px[(y + j) * g->w + x + i] = fg;
    }
}
__attribute__((unused)) static void gw_img(gwin *g, int x, int y, int w, int h, const uint32_t *src) {
    for (int j = 0; j < h; j++) for (int i = 0; i < w; i++)
        if (x + i >= 0 && x + i < g->w && y + j >= 0 && y + j < g->h) g->px[(y + j) * g->w + x + i] = src[j * w + i];
}
static int gw_in(int x, int y, int rx, int ry, int rw, int rh) { return x >= rx && x < rx + rw && y >= ry && y < ry + rh; }
__attribute__((unused)) static void gw_button(gwin *g, int x, int y, int w, int h, const char *label, int hot, uint32_t bg) {
    gw_rect(g, x, y, w, h, 0xb0b8c2); gw_rect(g, x + 1, y + 1, w - 2, h - 2, hot ? C_BTN_HI : bg);
    gw_text(g, x + (w - (int)strlen(label) * 8) / 2, y + (h - 16) / 2, label, C_TXT);
}
/* run a shell command in the background (reaped automatically) */
__attribute__((unused)) static void gw_spawn(const char *cmd) {
    pid_t p = fork();
    if (p == 0) { setsid(); execl("/bin/sh", "sh", "-c", cmd, (char *)NULL); _exit(127); }
}

/* run argv with stdout+stderr on a pipe (no shell involved); returns the read end, *pid = child */
__attribute__((unused)) static int gw_run(char *const av[], pid_t *pid) {
    int p[2];
    if (pipe(p)) return -1;
    pid_t c = fork();
    if (c == 0) { setsid(); dup2(p[1], 1); dup2(p[1], 2); close(p[0]); close(p[1]); execvp(av[0], av); _exit(127); }
    close(p[1]); *pid = c;
    return p[0];
}
