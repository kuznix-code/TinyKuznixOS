/* TinyKuznixOS - I2C-HID touchpad driver (polled), for laptops whose touchpad is an ELAN/Synaptics/... device on a
 * Synopsys DesignWare I2C controller (e.g. Lenovo 80YN).  No ACPI/AML interpreter exists yet, so instead of reading the
 * device from the ACPI namespace we probe:
 *   - AMD platform controllers at their fixed MMIO addresses (AMDI0010 and the older AMD0010 of Carrizo/Bristol Ridge: 0xFEDC2000 ...)
 *   - Intel LPSS controllers enumerated on PCI bus 0 (BAR0, reset released through the LPSS private registers)
 * and look for an HID-over-I2C device at the usual addresses (0x15 ELAN, 0x2c, 0x2a, 0x10, 0x20, 0x38, 0x4b, 0x50) with
 * the usual descriptor register 0x0001.  The touchpad's interrupt line (a GPIO) is not used: the input register is polled
 * every ~8 ms.  Multitouch ("Windows Precision Touchpad") reports are decoded into relative pointer motion + button.
 * Disable at runtime with `i2c_hid=0` in /etc/tk.conf, or at build time via `make menuconfig`. */
#include "../tk.h"

#if CONFIG_DRV_I2C_HID

#define IC_CON 0x00
#define IC_TAR 0x04
#define IC_DATA_CMD 0x10
#define IC_FS_HCNT 0x1C
#define IC_FS_LCNT 0x20
#define IC_INTR_MASK 0x30
#define IC_RAW_INTR 0x34
#define IC_CLR_ABRT 0x54
#define IC_ENABLE 0x6C
#define IC_STATUS 0x70
#define IC_RXFLR 0x78
#define IC_ABRT_SRC 0x80
#define IC_ENABLE_ST 0x9C
#define IC_COMP_TYPE 0xFC

static u64 tsc_us;
extern int g_i2c_hid_off;
extern int g_i2c_hid_addr;     /* /etc/tk.conf: i2c_hid_addr=0x15 forces the device address */
extern u64 g_i2c_hid_base;     /* /etc/tk.conf: i2c_hid_base=0xFEDC2000 forces the controller base */

static inline u32 rd(u64 b, int o) { return *(volatile u32 *)(b + (u64)o); }
static inline void wr(u64 b, int o, u32 v) { *(volatile u32 *)(b + (u64)o) = v; }
static void udelay(u64 us) { u64 e = rdtsc() + us * tsc_us; while (rdtsc() < e) __asm__ volatile("pause"); }

static int dw_present(u64 b) { return rd(b, IC_COMP_TYPE) == 0x44570140u; }

static int dw_enable(u64 b, int on) {
    wr(b, IC_ENABLE, on);
    for (int i = 0; i < 2000; i++) { if ((rd(b, IC_ENABLE_ST) & 1) == (u32)on) return 0; udelay(10); }
    return -1;
}
static int dw_setup(u64 b, int addr) {
    if (dw_enable(b, 0)) return -1;
    wr(b, IC_CON, 0x65);              /* master, fast mode (400 kHz), restart enable, slave disabled */
    if (!rd(b, IC_FS_HCNT) || !rd(b, IC_FS_LCNT)) { wr(b, IC_FS_HCNT, 150); wr(b, IC_FS_LCNT, 225); } /* ~150 MHz ic_clk */
    wr(b, IC_TAR, (u32)addr);
    wr(b, IC_INTR_MASK, 0);
    return dw_enable(b, 1);
}
/* write wn bytes, then (rn > 0) repeated-start and read rn bytes. Returns 0 on success */
static int dw_xfer(u64 b, int addr, const u8 *w, int wn, u8 *r, int rn) {
    if (dw_setup(b, addr)) return -1;
    rd(b, IC_CLR_ABRT);
    for (int i = 0; i < wn; i++) {
        u32 c = w[i];
        if (i == wn - 1 && !rn) c |= 0x200; /* STOP */
        wr(b, IC_DATA_CMD, c);
    }
    for (int i = 0; i < rn; i++) {
        u32 c = 0x100 | (i == 0 && wn ? 0x400 : 0) | (i == rn - 1 ? 0x200 : 0);
        wr(b, IC_DATA_CMD, c);
        /* the TX FIFO is shallow (usually 8-64): wait for room */
        for (int t = 0; t < 20000 && (rd(b, IC_STATUS) & 2) == 0; t++) udelay(5);
    }
    int got = 0;
    for (int t = 0; t < 40000 && got < rn; t++) {
        if (rd(b, IC_RAW_INTR) & 0x40) { rd(b, IC_CLR_ABRT); return -1; } /* TX_ABRT: no ACK (nobody there) */
        while (got < rn && rd(b, IC_RXFLR)) r[got++] = (u8)rd(b, IC_DATA_CMD);
        if (got < rn) udelay(10);
    }
    if (!rn) { for (int t = 0; t < 20000 && !(rd(b, IC_STATUS) & 4); t++) udelay(10); if (rd(b, IC_RAW_INTR) & 0x40) { rd(b, IC_CLR_ABRT); return -1; } return 0; }
    return got == rn ? 0 : -1;
}

/* ---- HID over I2C ---- */
static u64 hb;          /* controller base */
static int haddr;       /* device address */
static u16 in_reg, in_max, cmd_reg;
static int rep_id = -1, rep_x_max = 1000, rep_y_max = 1000;
static int have_dev, tp_len, tp_cc_off, tp_btn_off;
static u64 next_poll;
static int lx, ly, was_down, prev_btn;

static u16 le16(const u8 *p) { return (u16)(p[0] | (p[1] << 8)); }

/* very small report-descriptor scan: find the touchpad's report id (Digitizers/Touch Pad 0x0D/0x05) and the X/Y ranges */
static void scan_desc(const u8 *d, int n) {
    int page = 0, id = 0, usage = 0, in_tp = 0, got_x = 0, got_y = 0, last_usage = 0;
    for (int i = 0; i < n;) {
        u8 h = d[i];
        int sz = h & 3; if (sz == 3) sz = 4;
        int tag = h & 0xFC, v = 0;
        for (int k = 0; k < sz && i + 1 + k < n; k++) v |= d[i + 1 + k] << (8 * k);
        if (tag == 0x04) page = v;                       /* Usage Page */
        else if (tag == 0x08) { usage = v; last_usage = v; if (page == 0x0D && v == 0x05 && rep_id < 0) in_tp = 1; } /* Usage */
        else if (tag == 0x84) id = v;                    /* Report ID */
        else if (tag == 0x24 || tag == 0x25) {           /* Logical Maximum (sign handling: ranges are positive here) */
            if (sz == 2) { if (v >= 0x8000) v = 0; }
            if (in_tp && page == 0x01 && last_usage == 0x30 && !got_x && v > 0) { rep_x_max = v; got_x = 1; }
            if (in_tp && page == 0x01 && last_usage == 0x31 && !got_y && v > 0) { rep_y_max = v; got_y = 1; }
        }
        if (in_tp && rep_id < 0 && tag == 0xA0) rep_id = id; /* Collection (Application) inside the touchpad usage */
        (void)usage;
        i += 1 + sz;
    }
}

static int hid_probe(u64 b, int addr) {
    u8 reg[2] = {0x01, 0x00}, hd[30];
    /* AMD0010/AMDI0010 + ELAN060B: the pad can still be powering up after the firmware handed over, so retry a few times */
    int ok = 0;
    for (int t = 0; t < 3 && !ok; t++) { if (!dw_xfer(b, addr, reg, 2, hd, 30)) ok = 1; else udelay(50000); }
    if (!ok) return 0;
    if (le16(hd) != 30 || le16(hd + 2) != 0x0100) return 0;
    u16 rdlen = le16(hd + 4), rdreg = le16(hd + 6);
    in_reg = le16(hd + 8); in_max = le16(hd + 10); cmd_reg = le16(hd + 16);
    if (in_max < 4 || in_max > 256 || rdlen < 8 || rdlen > 2048) return 0;
    static u8 desc[2048];
    u8 rr[2] = {(u8)rdreg, (u8)(rdreg >> 8)};
    /* power on, then reset (HID-over-I2C commands: [cmdreg][power state][opcode]) */
    u8 pw[4] = {(u8)cmd_reg, (u8)(cmd_reg >> 8), 0x00, 0x08};
    u8 rs[4] = {(u8)cmd_reg, (u8)(cmd_reg >> 8), 0x00, 0x01};
    dw_xfer(b, addr, pw, 4, 0, 0);
    dw_xfer(b, addr, rs, 4, 0, 0);
    udelay(150000);
    u8 ir[2] = {(u8)in_reg, (u8)(in_reg >> 8)}, drain[2];
    dw_xfer(b, addr, ir, 2, drain, 2);               /* the reset-complete "0x0000" report */
    if (dw_xfer(b, addr, rr, 2, desc, rdlen) && dw_xfer(b, addr, rr, 2, desc, rdlen)) return 0;
    rep_id = -1; scan_desc(desc, rdlen);
    kprintf("i2c-hid: device 0x%x on %llx vid %x pid %x, input reg %x max %d, desc %d bytes, touchpad id %d x<=%d y<=%d\n",
            addr, (unsigned long long)b, le16(hd + 20), le16(hd + 22), in_reg, in_max, rdlen, rep_id, rep_x_max, rep_y_max);
    if (rep_id < 0 && le16(hd + 20) == 0x04f3 && in_max >= 8) rep_id = 0x04; /* ELAN pad whose descriptor scan failed: usual PTP id */
    if (rep_id < 0) return 0; /* not a touchpad (keyboard, touchscreen, sensor hub ...) */
    hb = b; haddr = addr;
    /* Windows Precision Touchpad layout: [len2][id][5 contacts x (flags, x2, y2)][scan time 2][contact count][button] */
    tp_cc_off = 2 + 1 + 5 * 5 + 2;
    tp_btn_off = tp_cc_off + 1;
    tp_len = in_max;
    return 1;
}

static int try_controller(u64 b) {
    static const u8 addrs[] = {0x15, 0x2c, 0x2a, 0x10, 0x20, 0x38, 0x4b, 0x50, 0x5d, 0x1a};
    if (!dw_present(b)) return 0;
    kprintf("i2c-hid: DesignWare controller at %llx\n", (unsigned long long)b);
    if (g_i2c_hid_addr > 0) { if (hid_probe(b, g_i2c_hid_addr)) return 1; }
    else for (unsigned i = 0; i < sizeof addrs; i++) if (hid_probe(b, addrs[i])) return 1;
    /* diagnostics: which addresses ACK at all? (a 1-byte read of each) - helps to find the touchpad's address on a new laptop */
    { char line[200]; int n = 0; u8 d;
      for (int a = 0x08; a < 0x78 && n < 180; a++) if (!dw_xfer(b, a, 0, 0, &d, 1)) n += ksnprintf(line + n, sizeof line - n, " 0x%x", a);
      if (n) kprintf("i2c-hid: addresses answering on %llx:%s (no HID descriptor found; try i2c_hid_addr=ADDR in /etc/tk.conf)\n", (unsigned long long)b, line); }
    dw_enable(b, 0);
    return 0;
}

void i2c_hid_init(u64 tsc_per_ms) {
    if (g_i2c_hid_off) return;
    tsc_us = tsc_per_ms / 1000; if (!tsc_us) tsc_us = 1000;
    if (g_i2c_hid_base) { vm_map_mmio(g_i2c_hid_base, 0x1000); if (try_controller(g_i2c_hid_base)) have_dev = 1; }
    static const u64 amd[] = {0xFEDC2000ULL, 0xFEDC3000ULL, 0xFEDC4000ULL, 0xFEDC5000ULL, 0xFEDC6000ULL, 0xFEDCB000ULL, 0xFEDC1000ULL, 0xFEDCC000ULL};
    for (unsigned i = 0; i < sizeof amd / sizeof *amd && !have_dev; i++) {
        vm_map_mmio(amd[i], 0x1000);
        if (try_controller(amd[i])) have_dev = 1;
    }
    for (int d = 0; d < 32 && !have_dev; d++)
        for (int f = 0; f < 8 && !have_dev; f++) {
            u32 id = pci_read32(0, d, f, 0);
            if ((id & 0xFFFF) != 0x8086) continue;
            u32 cls = pci_read32(0, d, f, 8) >> 8;
            if (cls != 0x118000 && cls != 0x0C8000) continue;
            u64 b;
            if (pci_map_bar_low(0, d, f, 0, 0x1000, 0xFE000000ULL + (u64)(d * 8 + f) * 0x2000, &b)) continue;
            vm_map_mmio(b, 0x1000);
            wr(b, 0x204, 0x7);                       /* LPSS: release the controller from reset */
            if (try_controller(b)) have_dev = 1;
        }
    if (have_dev) boot_ok("Input: I2C-HID touchpad at address 0x%x (polled)", haddr);
    else kprintf("i2c-hid: no I2C touchpad found\n");
}

void i2c_hid_poll(void) {
    if (!have_dev) return;
    u64 now = rdtsc();
    if (now < next_poll) return;
    next_poll = now + 8000 * tsc_us;
    u8 ir[2] = {(u8)in_reg, (u8)(in_reg >> 8)}, h[2];
    if (dw_xfer(hb, haddr, ir, 2, h, 2)) return;
    int len = le16(h);
    if (len <= 2 || len > tp_len) return;
    static u8 rep[260];
    if (dw_xfer(hb, haddr, ir, 2, rep, len)) return;
    if (rep[2] != rep_id) return;
    int flags = rep[3], x = le16(rep + 4), y = le16(rep + 6);
    int down = (flags & 2) != 0;                      /* tip switch of the first contact */
    int btn = len > tp_btn_off ? (rep[tp_btn_off] & 1) : 0;
    int dx = 0, dy = 0;
    if (down && was_down) { dx = (x - lx) * 1280 / rep_x_max; dy = (y - ly) * 720 / rep_y_max; }
    lx = x; ly = y; was_down = down;
    if (dx || dy || btn != prev_btn) { prev_btn = btn; ptr_event(dx, dy, 0, btn); }
}

#else
void i2c_hid_init(u64 t) { (void)t; }
void i2c_hid_poll(void) {}
#endif
