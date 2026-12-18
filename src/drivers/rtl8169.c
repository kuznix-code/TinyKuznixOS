/* TinyKuznixOS - Realtek RTL8169 / RTL8168 / RTL8111 gigabit Ethernet driver (polled), after wiki.osdev.org/RTL8169.
 * PCI 10ec:8169, 8168 (RTL8111/8168/8411), 8167, 8136 (fast ethernet), plus D-Link/other 8169 clones are not matched. */
#include "../net/net.h"

#if CONFIG_DRV_RTL8169
#define R_MAC 0x00
#define R_TNPDS 0x20
#define R_CR 0x37
#define R_TPPOLL 0x38
#define R_IMR 0x3C
#define R_ISR 0x3E
#define R_TCR 0x40
#define R_RCR 0x44
#define R_9346CR 0x50
#define R_PHYSTATUS 0x6C
#define R_RMS 0xDA
#define R_CPCR 0xE0
#define R_RDSAR 0xE4
#define R_MTPS 0xEC
#define NRX 32
#define NTX 16
struct d { u32 opts1, opts2; u64 addr; } __attribute__((packed));
static volatile u8 *mm;
static struct d *rx, *tx;
static u8 *rxb[NRX], *txb[NTX];
static u32 rx_next, tx_next;
static struct nic nic_r;

#define R8(o) (*(volatile u8 *)(mm + (o)))
#define R16(o) (*(volatile u16 *)(mm + (o)))
#define R32(o) (*(volatile u32 *)(mm + (o)))
static void ms(u64 n) { u64 e = uptime_us() + n * 1000; while (uptime_us() < e) __asm__ volatile("pause"); }

/* MDIO via PHYAR (0x60): write = bit31 set, read = bit31 becomes 1 when data is valid */
static u16 phy_rd(int reg) {
    R32(0x60) = (u32)reg << 16;
    for (int i = 0; i < 20; i++) { ms(1); if (R32(0x60) & 0x80000000u) break; }
    return (u16)R32(0x60);
}
static void phy_wr(int reg, u16 v) {
    R32(0x60) = 0x80000000u | ((u32)reg << 16) | v;
    for (int i = 0; i < 20; i++) { ms(1); if (!(R32(0x60) & 0x80000000u)) break; }
}
/* power the PHY up and restart autonegotiation (10/100/1000, full+half) so the link comes up without a driver from the OS */
static void phy_autoneg(void) {
    phy_wr(0x1F, 0);                    /* page 0 */
    phy_wr(4, 0x01E1);                  /* advertise 10/100 half+full */
    phy_wr(9, 0x0300);                  /* advertise 1000 half+full */
    phy_wr(0, 0x1200);                  /* autoneg enable + restart, power-down cleared */
}
static int r_link(void) { return (R8(R_PHYSTATUS) & 2) != 0; }
static int r_tx(const void *frame, u32 len) {
    if (len > 1514) return -1;
    struct d *t = &tx[tx_next];
    for (int i = 0; i < 20000 && (t->opts1 & 0x80000000u); i++) __asm__ volatile("pause");
    if (t->opts1 & 0x80000000u) return -1;
    memcpy(txb[tx_next], frame, len);
    t->addr = (u64)txb[tx_next]; t->opts2 = 0;
    u32 o = 0x80000000u | 0x30000000u | len | (tx_next == NTX - 1 ? 0x40000000u : 0); /* OWN | FS | LS | EOR */
    __asm__ volatile("" ::: "memory");
    t->opts1 = o;
    tx_next = (tx_next + 1) % NTX;
    R8(R_TPPOLL) = 0x40;                              /* normal priority poll */
    return 0;
}
static void r_poll(void) {
    for (int n = 0; n < 32; n++) {
        struct d *r = &rx[rx_next];
        if (r->opts1 & 0x80000000u) break;
        u32 len = r->opts1 & 0x3FFF;
        if ((r->opts1 & 0x30000000u) == 0x30000000u && !(r->opts1 & 0x00200000u) && len > 18) net_rx(rxb[rx_next], len - 4);
        r->opts1 = 0x80000000u | 2048 | (rx_next == NRX - 1 ? 0x40000000u : 0);
        rx_next = (rx_next + 1) % NRX;
    }
    R16(R_ISR) = 0xFFFF;
}

void rtl8169_init(void) {
    static const u16 ids[] = {0x8169, 0x8168, 0x8167, 0x8136, 0x8161};
    int fb = -1, fd = 0, ff = 0;
    for (int b = 0; b < 16 && fb < 0; b++)
        for (int d = 0; d < 32 && fb < 0; d++)
            for (int f = 0; f < 8 && fb < 0; f++) {
                u32 id = pci_read32(b, d, f, 0);
                if ((id & 0xFFFF) != 0x10EC) continue;
                for (unsigned i = 0; i < sizeof ids / sizeof *ids; i++) if ((id >> 16) == ids[i]) { fb = b; fd = d; ff = f; }
            }
    if (fb < 0 || nic_r.name[0]) return;
    u64 base;
    /* the PCIe parts (8168/8111) expose MMIO in BAR2 (64-bit), the old PCI 8169 in BAR1; try both, BAR2 first */
    if (pci_map_bar_low(fb, fd, ff, 2, 0x1000, 0xFD300000ULL, &base) && pci_map_bar_low(fb, fd, ff, 1, 0x1000, 0xFD300000ULL, &base)) return;
    mm = (volatile u8 *)base;
    R8(R_CR) = 0x10;                                  /* software reset */
    for (int i = 0; i < 100 && (R8(R_CR) & 0x10); i++) ms(1);
    if (R8(R_CR) & 0x10) return;
    for (int i = 0; i < 6; i++) nic_r.mac[i] = R8(R_MAC + i);
    rx = page_alloc(); tx = page_alloc();
    if (!rx || !tx) return;
    for (int i = 0; i < NRX; i++) {
        rxb[i] = page_alloc(); if (!rxb[i]) return;
        rx[i].addr = (u64)rxb[i]; rx[i].opts2 = 0;
        rx[i].opts1 = 0x80000000u | 2048 | (i == NRX - 1 ? 0x40000000u : 0);
    }
    for (int i = 0; i < NTX; i++) { txb[i] = page_alloc(); if (!txb[i]) return; tx[i].opts1 = i == NTX - 1 ? 0x40000000u : 0; tx[i].opts2 = 0; tx[i].addr = 0; }
    R8(R_9346CR) = 0xC0;                              /* unlock config registers */
    R16(R_CPCR) = R16(R_CPCR) & ~0x0003u;             /* no RX checksum / VLAN offload */
    R8(R_CR) = 0x0C;                                  /* RX + TX enable (the descriptor base must be set after this on some chips) */
    R32(R_RCR) = 0x0000E70Fu & ~0xE000u;              /* accept all/phys/multicast/broadcast, no FIFO threshold, unlimited DMA */
    R32(R_RCR) |= 0xE000u;
    R16(R_RMS) = 0x1FFF;
    R8(R_MTPS) = 0x3B;
    R32(R_TCR) = (R32(R_TCR) & ~0x03000700u) | 0x03000700u; /* IFG normal, max DMA burst */
    R32(R_TNPDS) = (u32)(u64)tx; R32(R_TNPDS + 4) = (u32)((u64)tx >> 32);
    R32(R_RDSAR) = (u32)(u64)rx; R32(R_RDSAR + 4) = (u32)((u64)rx >> 32);
    R16(R_IMR) = 0;                                   /* polled */
    R16(R_ISR) = 0xFFFF;
    R8(R_9346CR) = 0x00;
    phy_autoneg();
    for (int i = 0; i < 300 && !r_link(); i++) ms(10);   /* up to ~3 s for the link, so DHCP right after boot has a chance */
    kprintf("rtl8169: %02x:%02x:%02x:%02x:%02x:%02x link %s\n", nic_r.mac[0], nic_r.mac[1], nic_r.mac[2], nic_r.mac[3], nic_r.mac[4], nic_r.mac[5], r_link() ? "up" : "down");
    rx_next = 0; tx_next = 0;
    memcpy(nic_r.name, "eth0", 5);
    nic_r.link_up = r_link; nic_r.tx = r_tx; nic_r.poll = r_poll;
    nic_register(&nic_r);
}
#else
void rtl8169_init(void) {}
#endif
