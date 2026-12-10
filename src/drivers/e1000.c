/* TinyKuznixOS - Intel e1000 / e1000e (82540EM, 82545EM, 82574L ...) Ethernet driver, polled, legacy descriptors */
#include "../net/net.h"

#define R_CTRL 0x0000
#define R_STATUS 0x0008
#define R_IMC 0x00D8
#define R_RCTL 0x0100
#define R_TCTL 0x0400
#define R_TIPG 0x0410
#define R_RDBAL 0x2800
#define R_RDBAH 0x2804
#define R_RDLEN 0x2808
#define R_RDH 0x2810
#define R_RDT 0x2818
#define R_TDBAL 0x3800
#define R_TDBAH 0x3804
#define R_TDLEN 0x3808
#define R_TDH 0x3810
#define R_TDT 0x3818
#define R_MTA 0x5200
#define R_RAL 0x5400
#define R_RAH 0x5404
#define NRX 64
#define NTX 32

struct desc { u64 addr; u16 len; u8 cso, cmd, status, css; u16 special; } __attribute__((packed));
static volatile u8 *mmio;
static struct desc *rx, *tx;
static u8 *rxbuf[NRX];
static u8 *txbuf[NTX];
static u32 rx_next, tx_tail;
static struct nic nic_e1000;

static u32 rd(u32 r) { return *(volatile u32 *)(mmio + r); }
static void wr(u32 r, u32 v) { *(volatile u32 *)(mmio + r) = v; }
static void delay_ms(u64 ms) { u64 e = uptime_us() + ms * 1000; while (uptime_us() < e) __asm__ volatile("pause"); }

static int e_link(void) { return (rd(R_STATUS) & 2) != 0; }
static int e_tx(const void *frame, u32 len) {
    if (len > 1514) return -1;
    struct desc *d = &tx[tx_tail];
    for (int i = 0; i < 2000 && !(d->status & 1) && d->cmd; i++) __asm__ volatile("pause"); /* wait for the slot */
    memcpy(txbuf[tx_tail], frame, len);
    d->addr = (u64)txbuf[tx_tail]; d->len = (u16)len; d->cso = 0; d->cmd = 0x0B; /* EOP | IFCS | RS */ d->status = 0;
    tx_tail = (tx_tail + 1) % NTX;
    __asm__ volatile("" ::: "memory");
    wr(R_TDT, tx_tail);
    return 0;
}
static void e_poll(void) {
    for (int n = 0; n < 32; n++) {
        struct desc *d = &rx[rx_next];
        if (!(d->status & 1)) break;
        if ((d->status & 2) && d->len >= 14 && !(d->cso & 0xFF) ) net_rx(rxbuf[rx_next], d->len);
        d->status = 0;
        wr(R_RDT, rx_next);
        rx_next = (rx_next + 1) % NRX;
    }
}

void e1000_init(void) {
    static const u16 ids[] = {0x1000, 0x1001, 0x1004, 0x1008, 0x1009, 0x100C, 0x100D, 0x100E, 0x100F, 0x1010, 0x1011, 0x1012, 0x1013, 0x1015, 0x1016, 0x1017, 0x101E, 0x1026, 0x1027, 0x1028, 0x10D3};
    int fb = -1, fd = 0, ff = 0;
    for (int b = 0; b < 16 && fb < 0; b++)
        for (int d = 0; d < 32 && fb < 0; d++)
            for (int f = 0; f < 8 && fb < 0; f++) {
                u32 id = pci_read32(b, d, f, 0);
                if ((id & 0xFFFF) != 0x8086) continue;
                for (unsigned i = 0; i < sizeof ids / sizeof *ids; i++) if ((id >> 16) == ids[i]) { fb = b; fd = d; ff = f; }
            }
    if (fb < 0 || nic_e1000.name[0]) return;
    u64 base;
    if (pci_map_bar_low(fb, fd, ff, 0, 0x20000, 0xFD200000ULL, &base)) return;
    mmio = (volatile u8 *)base;
    wr(R_IMC, 0xFFFFFFFF);
    wr(R_CTRL, rd(R_CTRL) | (1u << 26)); /* reset */
    delay_ms(20);
    wr(R_IMC, 0xFFFFFFFF);
    wr(R_CTRL, (rd(R_CTRL) | (1u << 6) | (1u << 5)) & ~((1u << 3) | (1u << 31) | (1u << 30))); /* SLU, ASDE; no LRST/PHY_RST */
    u32 ral = rd(R_RAL), rah = rd(R_RAH);
    nic_e1000.mac[0] = (u8)ral; nic_e1000.mac[1] = (u8)(ral >> 8); nic_e1000.mac[2] = (u8)(ral >> 16); nic_e1000.mac[3] = (u8)(ral >> 24);
    nic_e1000.mac[4] = (u8)rah; nic_e1000.mac[5] = (u8)(rah >> 8);
    for (int i = 0; i < 128; i++) wr(R_MTA + i * 4, 0);
    rx = page_alloc(); tx = page_alloc();
    if (!rx || !tx) return;
    for (int i = 0; i < NRX; i++) { rxbuf[i] = page_alloc(); rx[i].addr = (u64)rxbuf[i]; rx[i].status = 0; }
    for (int i = 0; i < NTX; i++) { txbuf[i] = page_alloc(); tx[i].status = 1; tx[i].cmd = 0; }
    wr(R_RDBAL, (u32)(u64)rx); wr(R_RDBAH, (u32)((u64)rx >> 32)); wr(R_RDLEN, NRX * 16); wr(R_RDH, 0); wr(R_RDT, NRX - 1);
    wr(R_RCTL, (1u << 1) | (1u << 15) | (1u << 26) | (1u << 5)); /* EN | BAM | SECRC | LPE off, 2048 buffers */
    wr(R_TDBAL, (u32)(u64)tx); wr(R_TDBAH, (u32)((u64)tx >> 32)); wr(R_TDLEN, NTX * 16); wr(R_TDH, 0); wr(R_TDT, 0);
    wr(R_TCTL, (1u << 1) | (1u << 3) | (0x10u << 4) | (0x40u << 12));
    wr(R_TIPG, 0x0060200A);
    rx_next = 0; tx_tail = 0;
    memcpy(nic_e1000.name, "eth0", 5);
    nic_e1000.link_up = e_link; nic_e1000.tx = e_tx; nic_e1000.poll = e_poll;
    nic_register(&nic_e1000);
}
