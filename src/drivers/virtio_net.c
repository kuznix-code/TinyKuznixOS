/* TinyKuznixOS - virtio-net (legacy / transitional PCI interface through I/O ports), polled */
#include "../net/net.h"

#define VIRTIO_PCI_HOST_FEATURES 0
#define VIRTIO_PCI_GUEST_FEATURES 4
#define VIRTIO_PCI_QUEUE_PFN 8
#define VIRTIO_PCI_QUEUE_NUM 12
#define VIRTIO_PCI_QUEUE_SEL 14
#define VIRTIO_PCI_QUEUE_NOTIFY 16
#define VIRTIO_PCI_STATUS 18
#define VIRTIO_PCI_ISR 19
#define VIRTIO_PCI_CONFIG 20
#define HDR 10

struct vq {
    u16 n;
    u8 *mem;
    u8 *desc;
    u16 *avail_idx, *avail_ring;
    volatile u16 *used_idx;
    u8 *used_ring;
    u16 last_used, avail_cnt;
    u8 *bufs[256];
};
static u16 io;
static struct vq rxq, txq;
static struct nic nic_v;

static int vq_setup(struct vq *q, int idx) {
    outw(io + VIRTIO_PCI_QUEUE_SEL, (u16)idx);
    u16 n = inw(io + VIRTIO_PCI_QUEUE_NUM);
    if (!n) return -1;
    if (n > 256) n = 256;
    u64 desc_sz = 16ULL * n, avail_sz = 6 + 2ULL * n, used_sz = 6 + 8ULL * n;
    u64 used_off = (desc_sz + avail_sz + 4095) & ~4095ULL;
    u64 total = used_off + ((used_sz + 4095) & ~4095ULL);
    u8 *raw = kzalloc(total + 4096);
    if (!raw) return -1;
    q->mem = (u8 *)(((u64)raw + 4095) & ~4095ULL);
    q->n = n;
    q->desc = q->mem;
    q->avail_idx = (u16 *)(q->mem + desc_sz + 2);
    q->avail_ring = (u16 *)(q->mem + desc_sz + 4);
    q->used_idx = (volatile u16 *)(q->mem + used_off + 2);
    q->used_ring = q->mem + used_off + 4;
    outl(io + VIRTIO_PCI_QUEUE_PFN, (u32)((u64)q->mem >> 12));
    return 0;
}
static void put_desc(struct vq *q, int i, u64 addr, u32 len, u16 flags) {
    u8 *d = q->desc + 16 * i;
    *(u64 *)d = addr; *(u32 *)(d + 8) = len; *(u16 *)(d + 12) = flags; *(u16 *)(d + 14) = 0;
}
static void rx_post(int i) {
    put_desc(&rxq, i, (u64)rxq.bufs[i], 2048, 2); /* device-writable */
    rxq.avail_ring[*rxq.avail_idx % rxq.n] = (u16)i;
    __asm__ volatile("" ::: "memory");
    (*rxq.avail_idx)++;
}
static int v_tx(const void *frame, u32 len) {
    if (len > 1514) return -1;
    struct vq *q = &txq;
    /* reclaim completed buffers: this driver uses one in-flight slot per descriptor index in rotation */
    int i = q->avail_cnt % q->n;
    for (int w = 0; w < 100000 && (u16)(*q->avail_idx - q->last_used) >= q->n; w++) {
        while (q->last_used != *q->used_idx) q->last_used++;
    }
    u8 *b = q->bufs[i];
    memset(b, 0, HDR);
    memcpy(b + HDR, frame, len);
    put_desc(q, i, (u64)b, len + HDR, 0);
    q->avail_ring[*q->avail_idx % q->n] = (u16)i;
    __asm__ volatile("" ::: "memory");
    (*q->avail_idx)++;
    q->avail_cnt++;
    outw(io + VIRTIO_PCI_QUEUE_NOTIFY, 1);
    while (q->last_used != *q->used_idx) q->last_used++;
    return 0;
}
static void v_poll(void) {
    for (int n = 0; n < 32 && rxq.last_used != *rxq.used_idx; n++) {
        u8 *e = rxq.used_ring + 8 * (rxq.last_used % rxq.n);
        u32 id = *(u32 *)e, len = *(u32 *)(e + 4);
        if (id < rxq.n && len > HDR + 14) net_rx(rxq.bufs[id] + HDR, len - HDR);
        rxq.last_used++;
        if (id < rxq.n) rx_post((int)id);
        outw(io + VIRTIO_PCI_QUEUE_NOTIFY, 0);
    }
}
static int v_link(void) { return 1; }

void virtio_net_init(void) {
    int fb = -1, fd = 0, ff = 0;
    for (int b = 0; b < 16 && fb < 0; b++)
        for (int d = 0; d < 32 && fb < 0; d++)
            for (int f = 0; f < 8 && fb < 0; f++) {
                u32 id = pci_read32(b, d, f, 0);
                if ((id & 0xFFFF) != 0x1AF4) continue;
                u32 dev = id >> 16;
                if (dev == 0x1000 || dev == 0x1041) { fb = b; fd = d; ff = f; }
            }
    if (fb < 0) return;
    u32 bar0 = pci_read32(fb, fd, ff, 0x10);
    if (!(bar0 & 1)) { kprintf("virtio-net: modern-only device (no legacy I/O BAR) is not supported\n"); return; }
    io = (u16)(bar0 & ~3u);
    pci_write32(fb, fd, ff, 4, pci_read32(fb, fd, ff, 4) | 5); /* I/O space + bus master */
    outb(io + VIRTIO_PCI_STATUS, 0);
    outb(io + VIRTIO_PCI_STATUS, 1);
    outb(io + VIRTIO_PCI_STATUS, 3);
    u32 host = inl(io + VIRTIO_PCI_HOST_FEATURES);
    outl(io + VIRTIO_PCI_GUEST_FEATURES, host & (1u << 5)); /* MAC only */
    if (vq_setup(&rxq, 0) || vq_setup(&txq, 1)) return;
    for (int i = 0; i < rxq.n; i++) { rxq.bufs[i] = page_alloc(); }
    for (int i = 0; i < txq.n; i++) { txq.bufs[i] = page_alloc(); }
    for (int i = 0; i < rxq.n && i < 128; i++) rx_post(i);
    for (int i = 0; i < 6; i++) nic_v.mac[i] = inb(io + VIRTIO_PCI_CONFIG + i);
    outb(io + VIRTIO_PCI_STATUS, 7);
    outw(io + VIRTIO_PCI_QUEUE_NOTIFY, 0);
    memcpy(nic_v.name, "eth0", 5);
    nic_v.link_up = v_link; nic_v.tx = v_tx; nic_v.poll = v_poll;
    nic_register(&nic_v);
}
