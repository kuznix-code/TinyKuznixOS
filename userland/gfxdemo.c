/* gfxdemo - plasma drawn through the TinyKuznixOS framebuffer-blit syscall; press any key to exit (desktop mode) */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/syscall.h>
#define W 320
#define H 200
static uint32_t buf[W * H];
static const uint8_t sinT[64] = {128,140,152,165,176,188,198,208,218,226,234,240,245,250,253,254,255,254,253,250,245,240,234,226,218,208,198,188,176,165,152,140,128,115,103,90,79,67,57,47,37,29,21,15,10,5,2,1,0,1,2,5,10,15,21,29,37,47,57,67,79,90,103,115};
int main(void) {
    uint32_t fb[2];
    if (syscall(1000, fb) != 0 || !fb[0]) { puts("no framebuffer"); return 1; }
    int ox = ((int)fb[0] - W) / 2, oy = ((int)fb[1] - H) / 2;
    for (uint32_t t = 0;; t++) {
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            int v = (sinT[(x / 3 + t) & 63] + sinT[(y / 3 + t * 2) & 63] + sinT[((x + y) / 5 + t) & 63]) / 3;
            buf[y * W + x] = (v << 16) | (((v * 3) & 255) << 8) | (255 - v);
        }
        syscall(1001, ox, oy, W, H, buf);
        if (syscall(1002) >= 0) break;
        usleep(10000);
    }
    return 0;
}
