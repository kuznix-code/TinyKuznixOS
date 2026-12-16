/* tkplay - play a 16-bit PCM WAV through the kernel's HDA driver.   tkplay [-w] FILE.wav   (-w: wait until it finished) */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>
static uint32_t le32(const unsigned char *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
int main(int argc, char **argv) {
    int wait = 0, i = 1;
    if (i < argc && !strcmp(argv[i], "-w")) wait = 1, i++;
    if (i >= argc) { fprintf(stderr, "usage: tkplay [-w] file.wav\n"); return 2; }
    FILE *f = fopen(argv[i], "rb");
    if (!f) { perror(argv[i]); return 1; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n < 44 || n > (4 << 20)) { fprintf(stderr, "tkplay: bad file size\n"); return 1; }
    unsigned char *b = malloc((size_t)n);
    if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) { fprintf(stderr, "tkplay: read error\n"); return 1; }
    fclose(f);
    if (memcmp(b, "RIFF", 4) || memcmp(b + 8, "WAVE", 4)) { fprintf(stderr, "tkplay: not a WAV file\n"); return 1; }
    uint32_t rate = 0, ch = 0, bits = 0, dlen = 0; const unsigned char *d = NULL;
    for (long p = 12; p + 8 <= n;) {
        uint32_t sz = le32(b + p + 4);
        if (!memcmp(b + p, "fmt ", 4) && p + 24 <= n) { ch = b[p + 10] | b[p + 11] << 8; rate = le32(b + p + 12); bits = b[p + 22] | b[p + 23] << 8; }
        else if (!memcmp(b + p, "data", 4)) { d = b + p + 8; dlen = sz; if (p + 8 + (long)dlen > n) dlen = (uint32_t)(n - p - 8); break; }
        p += 8 + (long)sz + (sz & 1);
    }
    if (!d || bits != 16) { fprintf(stderr, "tkplay: need 16-bit PCM\n"); return 1; }
    if (dlen > (1u << 20)) dlen = 1u << 20;
    long r = syscall(1015, d, (long)dlen, (long)rate, (long)ch);
    if (r) { fprintf(stderr, "tkplay: no sound device or unsupported format (%ld)\n", r); return 1; }
    if (wait) syscall(1016);
    return 0;
}
