/* TinyKuznixOS - Intel High Definition Audio (PCI class 04:03) output driver: polled, immediate-command interface, one output
 * stream (16-bit stereo PCM at 44.1/48 kHz) routed to every connected line-out/speaker/headphone pin. Used for the startup and
 * shutdown sounds (CONFIG_SOUND). Exercised in QEMU (-device intel-hda -device hda-duplex); real codecs vary - see docs/SOUND.md. */
#include "../tk.h"

#if CONFIG_SOUND
int pci_map_bar_low(int b, int d, int f, int bar, u64 size, u64 fallback, u64 *base_out);

static volatile u8 *mm;
static int codec_mask, iss, oss, ready;
#define R8(o) (*(volatile u8 *)(mm + (o)))
#define R16(o) (*(volatile u16 *)(mm + (o)))
#define R32(o) (*(volatile u32 *)(mm + (o)))
static void dly(u64 us) { u64 e = uptime_us() + us; while (uptime_us() < e) cpu_relax(); }
static int wait_bit(u32 off, int w, u32 mask, u32 val, u64 us) {
    u64 e = uptime_us() + us;
    while (uptime_us() < e) { u32 v = w == 32 ? R32(off) : w == 16 ? R16(off) : R8(off); if ((v & mask) == val) return 1; cpu_relax(); }
    return 0;
}
/* Codec commands go through the CORB/RIRB rings (what every real controller supports); the immediate command registers are
 * optional in the spec and only the fallback here. 0xFFFFFFFF = timeout. */
static u32 *corb, *rirb;
static int rings, corb_wp, rirb_rp;
static void rings_init(void) {
    rings = 0;
    if (!corb) corb = page_alloc();
    if (!rirb) rirb = page_alloc();
    if (!corb || !rirb) return;
    R8(0x4C) = 0; R8(0x5C) = 0;
    wait_bit(0x4C, 8, 2, 0, 10000); wait_bit(0x5C, 8, 2, 0, 10000);
    R8(0x4E) = 2; R8(0x5E) = 2;                      /* 256 entries */
    R32(0x40) = (u32)(u64)corb; R32(0x44) = (u32)((u64)corb >> 32);
    R32(0x50) = (u32)(u64)rirb; R32(0x54) = (u32)((u64)rirb >> 32);
    R16(0x4A) = 0x8000; wait_bit(0x4A, 16, 0x8000, 0x8000, 1000);
    R16(0x4A) = 0; wait_bit(0x4A, 16, 0x8000, 0, 1000);
    R16(0x48) = 0; R16(0x58) = 0x8000;
    R16(0x5A) = 1;
    corb_wp = rirb_rp = 0;
    R8(0x4C) = 2; R8(0x5C) = 2;                      /* DMA run */
    rings = wait_bit(0x4C, 8, 2, 2, 10000) && wait_bit(0x5C, 8, 2, 2, 10000);
}
static u32 ring_verb(u32 cmd) {
    corb_wp = (corb_wp + 1) & 255;
    corb[corb_wp] = cmd;
    __asm__ volatile("mfence" ::: "memory");
    R16(0x48) = (u16)corb_wp;
    u64 e = uptime_us() + 20000;
    while (uptime_us() < e) {
        while (rirb_rp != (R16(0x58) & 255)) {
            rirb_rp = (rirb_rp + 1) & 255;
            __asm__ volatile("" ::: "memory");
            u32 v = ((volatile u32 *)rirb)[rirb_rp * 2], ex = ((volatile u32 *)rirb)[rirb_rp * 2 + 1];
            R8(0x5D) = 5;
            if (!(ex & 0x10)) return v;              /* unsolicited responses are skipped */
        }
        cpu_relax();
    }
    return 0xFFFFFFFF;
}
static u32 imm_verb(u32 cmd) {
    R16(0x68) = 2; /* clear IRV */
    if (!wait_bit(0x68, 16, 1, 0, 10000)) return 0xFFFFFFFF;
    R32(0x60) = cmd;
    R16(0x68) = 1;
    if (!wait_bit(0x68, 16, 3, 2, 20000)) return 0xFFFFFFFF;
    return R32(0x64);
}
static u32 verb(int codec, int nid, u32 v20) {
    u32 cmd = ((u32)codec << 28) | ((u32)nid << 20) | v20;
    if (rings) {
        u32 v = ring_verb(cmd);
        if (v != 0xFFFFFFFF) return v;
        rings = 0; R8(0x4C) = 0; R8(0x5C) = 0;       /* rings are dead: use the immediate interface from now on */
    }
    return imm_verb(cmd);
}
static u32 gp(int c, int n, int p) { return verb(c, n, 0xF0000 | p); }
static void set12(int c, int n, u32 vb, u32 v8) { verb(c, n, (vb << 8) | (v8 & 0xFF)); }
static void set4(int c, int n, u32 vb, u32 v16) { verb(c, n, (vb << 16) | (v16 & 0xFFFF)); }

static int out_dacs[8][2], n_out; /* (codec, nid) of converters fed with the stream */

/* unmute both amplifiers of a widget at 0 dB; each direction has its own capabilities (and may only have a mute bit) */
static void unmute(int c, int n, u32 wcaps, int afg) {
    if (wcaps & 4) {                                 /* output amp */
        u32 a = gp(c, (wcaps & 8) ? n : afg, 0x12);  /* bit 3: the widget overrides the function group's amp parameters */
        set4(c, n, 0x3, 0xB000 | (a & 0x7F));
    }
    if (wcaps & 2) {                                 /* input amps (mixers/selectors), one per connection */
        u32 a = gp(c, (wcaps & 8) ? n : afg, 0x0D);
        for (int i = 0; i < 8; i++) set4(c, n, 0x3, 0x7000 | (i << 8) | (a & 0x7F));
    }
}
/* depth-first search from `nid` to an audio-output converter; configures the path on the way back */
static int route(int c, int nid, int depth, int afg) {
    u32 caps = gp(c, nid, 9), type = (caps >> 20) & 0xF;
    set12(c, nid, 0x705, 0); /* D0 */
    if (type == 0) { /* DAC */
        unmute(c, nid, caps, afg);
        set12(c, nid, 0x706, 0x10); /* stream 1, channel 0 */
        set4(c, nid, 0x2, 0x4011);  /* 44.1 kHz 16-bit stereo; reprogrammed per play */
        for (int i = 0; i < n_out; i++) if (out_dacs[i][0] == c && out_dacs[i][1] == nid) return 1;
        if (n_out < 8) { out_dacs[n_out][0] = c; out_dacs[n_out][1] = nid; n_out++; }
        return 1;
    }
    if (depth >= 3 || (type != 2 && type != 3 && type != 4)) return 0;
    u32 cl = gp(c, nid, 0xE);
    int n = cl & 0x7F, longf = (cl >> 7) & 1, found = 0;
    if (n > 32) n = 32;
    unmute(c, nid, caps, afg);
    for (int i = 0; i < n; i++) {
        u32 e, id;
        if (longf) { e = verb(c, nid, 0xF0200 | (i & ~1)); id = (e >> ((i & 1) * 16)) & 0xFFFF; }
        else { e = verb(c, nid, 0xF0200 | (i & ~3)); id = (e >> ((i & 3) * 8)) & 0xFF; }
        if (!id) continue;
        if (route(c, (int)id, depth + 1, afg)) { if (n > 1) set12(c, nid, 0x701, (u32)i); found = 1; break; }
    }
    return found;
}
static void codec_setup(int c) {
    u32 vid = gp(c, 0, 0), sub = gp(c, 0, 4);
    if (sub == 0xFFFFFFFF) { kprintf("hda: codec %d does not answer\n", c); return; }
    kprintf("hda: codec %d: %04x:%04x\n", c, vid >> 16, vid & 0xFFFF);
    int fg0 = (sub >> 16) & 0xFF, nfg = sub & 0xFF;
    for (int f = fg0; f < fg0 + nfg; f++) {
        if ((gp(c, f, 5) & 0xFF) != 1) continue; /* audio function group */
        set12(c, f, 0x705, 0);
        dly(10000);                                  /* let the function group power up */
        u32 w = gp(c, f, 4);
        int w0 = (w >> 16) & 0xFF, nw = w & 0xFF;
        for (int n = w0; n < w0 + nw; n++) {
            u32 caps = gp(c, n, 9);
            if (((caps >> 20) & 0xF) != 4) continue; /* pin complex */
            u32 cfg = verb(c, n, 0xF1C00);
            int dev = (cfg >> 20) & 0xF, conn = (cfg >> 30) & 3;
            if (conn == 1 || !(dev == 0 || dev == 1 || dev == 2)) continue; /* not connected / not an output */
            if (!(gp(c, n, 0xC) & 0x10)) continue; /* no output capability */
            if (!route(c, n, 0, f)) { kprintf("hda: pin %d: no path to a converter\n", n); continue; }
            kprintf("hda: pin %d: %s\n", n, dev == 0 ? "line out" : dev == 1 ? "speaker" : "headphones");
            set12(c, n, 0x707, 0x40);                        /* pin: output enable */
            if (gp(c, n, 0xC) & 0x10000) set12(c, n, 0x70C, 2); /* EAPD on */
        }
    }
}

static void hda_try(int fb, int fd, int ff) {
    u64 base;
    if (pci_map_bar_low(fb, fd, ff, 0, 0x4000, 0xFD400000ULL, &base)) return;
    mm = (volatile u8 *)base;
    n_out = 0;
    u32 vendor = pci_read32(fb, fd, ff, 0) & 0xFFFF;
    if (vendor == 0x1022 || vendor == 0x1002) {      /* AMD / ATI: enable cache snooping for DMA (PCI config byte 0x42) */
        u32 v = pci_read32(fb, fd, ff, 0x40);
        pci_write32(fb, fd, ff, 0x40, (v & ~(7u << 16)) | (2u << 16));
    }
    pci_write32(fb, fd, ff, 0x44, pci_read32(fb, fd, ff, 0x44) & ~7u); /* TCSEL: traffic class 0 */
    R32(0x08) = 0;                                   /* enter reset */
    if (!wait_bit(0x08, 32, 1, 0, 100000)) return;
    dly(200);
    R32(0x08) = 1;                                   /* leave reset */
    if (!wait_bit(0x08, 32, 1, 1, 100000)) return;
    dly(10000);                                      /* codecs announce themselves after reset */
    u16 gcap = R16(0);
    iss = (gcap >> 8) & 0xF; oss = (gcap >> 12) & 0xF;
    codec_mask = R16(0x0E) & 0x7FFF;
    if (!oss || !codec_mask) return;
    rings_init();
    for (int c = 0; c < 15; c++) if (codec_mask & (1 << c)) codec_setup(c);
    if (!n_out) return;
    ready = 1;
    boot_ok("Sound: HDA %04x:%04x (%d output converter%s)", pci_read32(fb, fd, ff, 0) & 0xFFFF, pci_read32(fb, fd, ff, 0) >> 16, n_out, n_out == 1 ? "" : "s");
}
/* every HDA controller (PCI class 04:03) is tried until one has a codec with an output path; AMD (1022: Family 15h/17h
 * Azalia, 780/790/FCH) controllers come first, so the onboard codec wins over the GPU's HDMI audio (1002: / 10de:) */
void hda_init(void) {
    for (int pass = 0; pass < 2 && !ready; pass++)
        for (int b = 0; b < 256 && !ready; b++)
            for (int d = 0; d < 32 && !ready; d++)
                for (int f = 0; f < 8 && !ready; f++) {
                    u32 id = pci_read32(b, d, f, 0);
                    if ((id & 0xFFFF) == 0xFFFF) continue;
                    if ((pci_read32(b, d, f, 8) >> 8) != 0x040300) continue;
                    if ((pass == 0) != ((id & 0xFFFF) == 0x1022)) continue;
                    hda_try(b, d, f);
                }
}
int hda_present(void) { return ready; }

/* ---- playback ---- */
#define MAXPG 256
static void *pages[MAXPG];
static int npages, playing;
static u32 cbl;
static u64 play_end_us;
static void sd_stop(void) {
    u32 sd = 0x80 + 0x20 * iss;
    R8(sd) = 0;                                      /* RUN off */
    R8(sd) = 1; wait_bit(sd, 8, 1, 1, 1000);         /* SRST */
    R8(sd) = 0; wait_bit(sd, 8, 1, 0, 1000);
}
static void release(void) {
    if (!playing) return;
    sd_stop();
    for (int i = 0; i < npages; i++) page_free(pages[i]);
    npages = 0; playing = 0;
}
void hda_poll(void) { if (playing && uptime_us() >= play_end_us) release(); }
int hda_busy(void) { hda_poll(); return playing; }

/* data: 16-bit PCM in user memory (already validated by the caller) */
s64 hda_play(const u8 *data, u64 len, u32 rate, u32 ch) {
    if (!ready) return -19;                          /* ENODEV */
    if (ch != 1 && ch != 2) return -22;
    u16 fmt;
    if (rate == 44100) fmt = 0x4010; else if (rate == 48000) fmt = 0x0010; else if (rate == 22050) fmt = 0x4110;
    else if (rate == 32000) fmt = 0x0A10; else if (rate == 24000) fmt = 0x0110; else return -22;
    fmt |= (u16)(ch - 1);
    release();
    u64 maxb = (u64)(MAXPG - 1) * PAGE;
    if (len > maxb) len = maxb;
    len &= ~127ULL;
    if (len < 128) return -22;
    u64 np = (len + PAGE - 1) / PAGE;
    u8 *bdl = page_alloc();
    if (!bdl) return -12;
    for (u64 i = 0; i < np; i++) {
        pages[i] = page_alloc();
        if (!pages[i]) { for (u64 k = 0; k < i; k++) page_free(pages[k]); page_free(bdl); return -12; }
        u64 n = len - i * PAGE; if (n > PAGE) n = PAGE;
        memcpy(pages[i], data + i * PAGE, n);
        u64 *e = (u64 *)(bdl + i * 16);
        e[0] = (u64)pages[i]; ((u32 *)e)[2] = (u32)n; ((u32 *)e)[3] = 0;
    }
    pages[np] = bdl; npages = (int)np + 1; playing = 1;  /* the BDL page is freed with the data pages */
    cbl = (u32)len;
    for (int i = 0; i < n_out; i++) set4(out_dacs[i][0], out_dacs[i][1], 0x2, fmt);
    u32 sd = 0x80 + 0x20 * iss;
    sd_stop();
    R32(sd + 0x08) = cbl;
    R16(sd + 0x0C) = (u16)(np - 1);
    R16(sd + 0x12) = fmt;
    R32(sd + 0x18) = (u32)(u64)bdl; R32(sd + 0x1C) = (u32)((u64)bdl >> 32);
    R8(sd + 2) = 0x10;                               /* stream tag 1 */
    R8(sd) = 2;                                      /* RUN */
    u32 bps = rate * ch * 2;
    play_end_us = uptime_us() + (u64)len * 1000000 / bps + 150000;
    return 0;
}
#else
void hda_init(void) {}
int hda_present(void) { return 0; }
void hda_poll(void) {}
int hda_busy(void) { return 0; }
s64 hda_play(const u8 *data, u64 len, u32 rate, u32 ch) { (void)data; (void)len; (void)rate; (void)ch; return -38; }
#endif
