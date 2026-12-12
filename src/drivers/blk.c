/* TinyKuznixOS - block devices: a tiny block layer (/dev/<disk> nodes, byte-granular read/write, /proc/partitions)
 * plus polled drivers for virtio-blk (legacy/transitional), AHCI (SATA) and NVMe, and a read-only /dev/initrd.
 * Everything is synchronous: one command in flight, 64 KiB bounce buffer in identity-mapped (DMA-able) memory. */
#include "../tk.h"

#define BLK_MAX 16
#define BOUNCE (64 * 1024)

struct blkdev {
    char name[16];
    u64 sectors;
    u32 ssz;
    int ro;
    void *priv;
    int (*io)(struct blkdev *d, u64 lba, u32 cnt, void *buf, int wr); /* buf = DMA-safe bounce buffer, cnt*ssz <= BOUNCE */
    int (*flush)(struct blkdev *d);                                   /* optional: write the drive cache out */
};
static struct blkdev *bdevs[BLK_MAX];
static int nbd;
static u8 *bounce;

/* ---------------------------------------------------------------- block layer */
static void blk_register(struct blkdev *d) {
    if (nbd >= BLK_MAX) return;
    char path[32];
    ksnprintf(path, sizeof path, "/dev/%s", d->name);
    struct inode *i = vfs_mkdev(path, S_IFBLK | 0660, IK_BLK, (8u << 8) | (u32)nbd);
    if (i) i->size = d->sectors * d->ssz;
    bdevs[nbd++] = d;
    u64 mb = d->sectors * d->ssz >> 20;
    if (strcmp(d->name, "initrd")) boot_ok("Disk %s: %llu MiB, %u-byte sectors%s", d->name, mb, d->ssz, d->ro ? " (read-only)" : "");
}

int blk_count(void) { return nbd; }
int blk_info(int i, char *name, u64 *bytes, u32 *ssz, int *ro) {
    if (i < 0 || i >= nbd) return -1;
    strncpy0(name, bdevs[i]->name, 16);
    *bytes = bdevs[i]->sectors * bdevs[i]->ssz;
    *ssz = bdevs[i]->ssz;
    *ro = bdevs[i]->ro;
    return 0;
}
u64 blk_size_of(struct inode *ino) {
    int idx = (int)(ino->rdev & 0xFF);
    return idx < nbd ? bdevs[idx]->sectors * bdevs[idx]->ssz : 0;
}
u32 blk_ssz_of(struct inode *ino) {
    int idx = (int)(ino->rdev & 0xFF);
    return idx < nbd ? bdevs[idx]->ssz : 512;
}

/* read (wr=0) or write (wr=1) n bytes at byte offset pos; partial sectors are read-modify-written */
s64 blk_rw(struct inode *ino, u64 pos, void *buf, u64 n, int wr) {
    int idx = (int)(ino->rdev & 0xFF);
    if (idx >= nbd) return -ENXIO;
    struct blkdev *d = bdevs[idx];
    u64 total = d->sectors * d->ssz;
    if (wr && d->ro) return -EROFS;
    if (pos >= total) return wr && n ? -ENOSPC : 0;
    if (n > total - pos) n = total - pos;
    u8 *p = buf;
    u64 done = 0;
    u32 ssz = d->ssz;
    u32 maxs = BOUNCE / ssz;
    while (done < n) {
        u64 cur = pos + done;
        u64 lba = cur / ssz;
        u32 off = (u32)(cur % ssz);
        u64 left = n - done;
        u32 cnt = (u32)((off + left + ssz - 1) / ssz);
        if (cnt > maxs) cnt = maxs;
        u64 span = (u64)cnt * ssz - off; /* bytes of the request covered by this transfer */
        if (span > left) span = left;
        if (!wr) {
            if (d->io(d, lba, cnt, bounce, 0)) return done ? (s64)done : -EIO;
            memcpy(p + done, bounce + off, span);
        } else {
            if (off || (span % ssz)) /* partial first/last sector: read, patch, write back */
                if (d->io(d, lba, cnt, bounce, 0)) return done ? (s64)done : -EIO;
            memcpy(bounce + off, p + done, span);
            if (d->io(d, lba, cnt, bounce, 1)) return done ? (s64)done : -EIO;
        }
        done += span;
    }
    return (s64)done;
}

int blk_flush(struct inode *ino) {
    int idx = (int)(ino->rdev & 0xFF);
    if (idx >= nbd) return -ENXIO;
    return bdevs[idx]->flush && bdevs[idx]->flush(bdevs[idx]) ? -EIO : 0;
}
void blk_flush_all(void) {
    for (int i = 0; i < nbd; i++) if (bdevs[i]->flush) bdevs[i]->flush(bdevs[i]);
}

/* ---------------------------------------------------------------- helpers */
static void udelay(u64 us) { u64 e = uptime_us() + us; while (uptime_us() < e) __asm__ volatile("pause"); }
static int wait_for(volatile u32 *reg, u32 mask, u32 val, u64 ms) {
    u64 e = uptime_us() + ms * 1000;
    while (uptime_us() < e) {
        if ((*reg & mask) == val) return 0;
        __asm__ volatile("pause");
    }
    return (*reg & mask) == val ? 0 : -1;
}

typedef void (*pci_cb)(int b, int d, int f, u32 id, u32 cls);
static void pci_scan(pci_cb cb) {
    for (int b = 0; b < 256; b++)
        for (int d = 0; d < 32; d++) {
            u32 id0 = pci_read32(b, d, 0, 0);
            if ((id0 & 0xFFFF) == 0xFFFF) continue;
            u32 hdr = (pci_read32(b, d, 0, 0x0C) >> 16) & 0xFF;
            int nf = (hdr & 0x80) ? 8 : 1;
            for (int f = 0; f < nf; f++) {
                u32 id = pci_read32(b, d, f, 0);
                if ((id & 0xFFFF) == 0xFFFF) continue;
                cb(b, d, f, id, pci_read32(b, d, f, 8) >> 8);
            }
        }
}

/* ---------------------------------------------------------------- initrd (read-only memory disk) */
static struct blkdev initrd_dev;
static int initrd_io(struct blkdev *d, u64 lba, u32 cnt, void *buf, int wr) {
    (void)d;
    if (wr) return -1;
    u64 sz = g_bi->initrd_size;
    for (u32 i = 0; i < cnt; i++) {
        u64 off = (lba + i) * 512;
        u8 *dst = (u8 *)buf + (u64)i * 512;
        if (off >= sz) memset(dst, 0, 512);
        else {
            u64 n = sz - off < 512 ? sz - off : 512;
            memcpy(dst, g_bi->initrd + off, n);
            if (n < 512) memset(dst + n, 0, 512 - n);
        }
    }
    return 0;
}

/* ---------------------------------------------------------------- virtio-blk (legacy I/O interface, like virtio-net) */
#define VIRTIO_PCI_GUEST_FEATURES 4
#define VIRTIO_PCI_QUEUE_PFN 8
#define VIRTIO_PCI_QUEUE_NUM 12
#define VIRTIO_PCI_QUEUE_SEL 14
#define VIRTIO_PCI_QUEUE_NOTIFY 16
#define VIRTIO_PCI_STATUS 18
#define VIRTIO_PCI_CONFIG 20

struct vblk {
    u16 io;
    u16 n;
    u8 *mem;
    u8 *desc;
    volatile u16 *avail_idx, *avail_ring;
    volatile u16 *used_idx;
    u16 last_used;
    u8 *req; /* header(16) + status(1) */
};
static int vblk_io(struct blkdev *bd, u64 lba, u32 cnt, void *buf, int wr) {
    struct vblk *v = bd->priv;
    u8 *hdr = v->req;
    *(u32 *)hdr = wr ? 1 : 0; /* VIRTIO_BLK_T_OUT / _IN */
    *(u32 *)(hdr + 4) = 0;
    *(u64 *)(hdr + 8) = lba * (bd->ssz / 512);
    hdr[16] = 0xFF;
    u8 *d = v->desc;
    *(u64 *)d = (u64)hdr; *(u32 *)(d + 8) = 16; *(u16 *)(d + 12) = 1; *(u16 *)(d + 14) = 1;
    *(u64 *)(d + 16) = (u64)buf; *(u32 *)(d + 24) = cnt * bd->ssz; *(u16 *)(d + 28) = (wr ? 0 : 2) | 1; *(u16 *)(d + 30) = 2;
    *(u64 *)(d + 32) = (u64)(hdr + 16); *(u32 *)(d + 40) = 1; *(u16 *)(d + 44) = 2; *(u16 *)(d + 46) = 0;
    v->avail_ring[*v->avail_idx % v->n] = 0;
    __asm__ volatile("" ::: "memory");
    (*v->avail_idx)++;
    outw(v->io + VIRTIO_PCI_QUEUE_NOTIFY, 0);
    u64 e = uptime_us() + 5000000;
    while (*v->used_idx == v->last_used) {
        if (uptime_us() > e) return -1;
        __asm__ volatile("pause");
    }
    v->last_used = *v->used_idx;
    return hdr[16] == 0 ? 0 : -1;
}
static int nvd;
static void vblk_probe(int b, int d, int f, u32 id, u32 cls) {
    (void)cls;
    if ((id & 0xFFFF) != 0x1AF4 || ((id >> 16) != 0x1001 && (id >> 16) != 0x1042)) return;
    u32 bar0 = pci_read32(b, d, f, 0x10);
    if (!(bar0 & 1)) { kprintf("virtio-blk: modern-only device (no legacy I/O BAR) is not supported\n"); return; }
    struct vblk *v = kzalloc(sizeof *v);
    static struct blkdev slots[4];
    if (!v || nvd >= 4) return;
    v->io = (u16)(bar0 & ~3u);
    pci_write32(b, d, f, 4, pci_read32(b, d, f, 4) | 5);
    outb(v->io + VIRTIO_PCI_STATUS, 0);
    outb(v->io + VIRTIO_PCI_STATUS, 1);
    outb(v->io + VIRTIO_PCI_STATUS, 3);
    outl(v->io + VIRTIO_PCI_GUEST_FEATURES, 0);
    outw(v->io + VIRTIO_PCI_QUEUE_SEL, 0);
    u16 n = inw(v->io + VIRTIO_PCI_QUEUE_NUM); /* legacy: the ring must be laid out for exactly the size the device reports */
    if (!n) return;
    u64 desc_sz = 16ULL * n, avail_sz = 6 + 2ULL * n, used_sz = 6 + 8ULL * n;
    u64 used_off = (desc_sz + avail_sz + 4095) & ~4095ULL;
    u64 total = used_off + ((used_sz + 4095) & ~4095ULL);
    u8 *raw = kzalloc(total + 4096);
    if (!raw) return;
    v->mem = (u8 *)(((u64)raw + 4095) & ~4095ULL);
    v->n = n;
    v->desc = v->mem;
    v->avail_idx = (volatile u16 *)(v->mem + desc_sz + 2);
    v->avail_ring = (volatile u16 *)(v->mem + desc_sz + 4);
    v->used_idx = (volatile u16 *)(v->mem + used_off + 2);
    v->req = page_alloc();
    if (!v->req) return;
    outl(v->io + VIRTIO_PCI_QUEUE_PFN, (u32)((u64)v->mem >> 12));
    outb(v->io + VIRTIO_PCI_STATUS, 7);
    u64 cap = (u64)inl(v->io + VIRTIO_PCI_CONFIG) | ((u64)inl(v->io + VIRTIO_PCI_CONFIG + 4) << 32);
    struct blkdev *bd = &slots[nvd];
    ksnprintf(bd->name, sizeof bd->name, "vd%c", 'a' + nvd);
    bd->sectors = cap; bd->ssz = 512; bd->priv = v; bd->io = vblk_io;
    nvd++;
    blk_register(bd);
}

/* ---------------------------------------------------------------- AHCI (SATA) */
struct ahci_port {
    volatile u8 *regs;
    u8 *clb, *fb, *ct;
    int s64;
};
static u32 ahr(volatile u8 *p, u32 off) { return *(volatile u32 *)(p + off); }
static void ahw(volatile u8 *p, u32 off, u32 v) { *(volatile u32 *)(p + off) = v; }

static int ahci_cmd(struct ahci_port *ap, u8 cmd, u64 lba, u32 cnt, void *buf, u32 bytes, int wr, int ssz_unused) {
    (void)ssz_unused;
    volatile u8 *p = ap->regs;
    u8 *ct = ap->ct;
    memset(ct, 0, 0x80 + 16);
    u8 *fis = ct;
    fis[0] = 0x27; fis[1] = 0x80; fis[2] = cmd; fis[7] = 0x40; /* H2D register FIS, command bit, LBA mode */
    fis[4] = (u8)lba; fis[5] = (u8)(lba >> 8); fis[6] = (u8)(lba >> 16);
    fis[8] = (u8)(lba >> 24); fis[9] = (u8)(lba >> 32); fis[10] = (u8)(lba >> 40);
    fis[12] = (u8)cnt; fis[13] = (u8)(cnt >> 8);
    u8 *prd = ct + 0x80;
    *(u64 *)prd = (u64)buf; *(u32 *)(prd + 12) = bytes - 1;
    u32 *hd = (u32 *)ap->clb;
    hd[0] = 5 | (wr ? (1u << 6) : 0) | (1u << 16); /* CFL=5 dwords, W, PRDTL=1 */
    hd[1] = 0;
    *(u64 *)(hd + 2) = (u64)ct;
    ahw(p, 0x10, 0xFFFFFFFF); /* clear IS */
    if (wait_for((volatile u32 *)(p + 0x20), 0x88, 0, 1000)) return -1; /* TFD BSY|DRQ clear */
    ahw(p, 0x38, 1); /* CI slot 0 */
    u64 e = uptime_us() + 8000000;
    for (;;) {
        if (!(ahr(p, 0x38) & 1)) break;
        if (ahr(p, 0x10) & (1u << 30)) return -1; /* task file error */
        if (uptime_us() > e) return -1;
        __asm__ volatile("pause");
    }
    if (ahr(p, 0x10) & (1u << 30)) return -1;
    return 0;
}
static int ahci_io(struct blkdev *bd, u64 lba, u32 cnt, void *buf, int wr) {
    return ahci_cmd(bd->priv, wr ? 0x35 : 0x25, lba, cnt, buf, cnt * bd->ssz, wr, 0);
}
static int ahci_flush(struct blkdev *bd) { return ahci_cmd(bd->priv, 0xEA, 0, 0, bounce, 1, 0, 0); } /* FLUSH CACHE EXT, no data */
static int nsd;
static void ahci_probe(int b, int d, int f, u32 id, u32 cls) {
    (void)id;
    if ((cls >> 8) != 0x0106 || (cls & 0xFF) != 0x01) return;
    u64 base;
    if (pci_map_bar_low(b, d, f, 5, 0x2000, 0xFD400000ULL + (u64)nsd * 0x10000, &base)) return;
    volatile u8 *h = (volatile u8 *)base;
    ahw(h, 0x04, ahr(h, 0x04) | (1u << 31)); /* GHC.AE */
    u32 cap = ahr(h, 0x00), pi = ahr(h, 0x0C);
    int s64 = (cap >> 31) & 1;
    static struct blkdev slots[8];
    static struct ahci_port ports[8];
    for (int pn = 0; pn < 32; pn++) {
        if (!(pi & (1u << pn)) || nsd >= 8) continue;
        volatile u8 *p = h + 0x100 + pn * 0x80;
        u32 ssts = ahr(p, 0x28);
        if ((ssts & 0xF) != 3 || ((ssts >> 8) & 0xF) != 1) continue; /* no device / no phy communication */
        if (ahr(p, 0x24) != 0x00000101) continue;                      /* SATA disk only (not ATAPI) */
        /* stop the engine, set up the command list + received-FIS area, restart */
        ahw(p, 0x18, ahr(p, 0x18) & ~1u);
        if (wait_for((volatile u32 *)(p + 0x18), 1u << 15, 0, 500)) continue;
        ahw(p, 0x18, ahr(p, 0x18) & ~(1u << 4));
        wait_for((volatile u32 *)(p + 0x18), 1u << 14, 0, 500);
        u8 *mem = page_alloc_contig(2);
        if (!mem) continue;
        if (!s64 && (u64)mem >= (1ULL << 32)) continue;
        memset(mem, 0, 8192);
        struct ahci_port *ap = &ports[nsd];
        ap->regs = p; ap->s64 = s64;
        ap->clb = mem;           /* 1 KiB aligned command list (page aligned here) */
        ap->fb = mem + 1024;     /* 256 B aligned FIS area */
        ap->ct = mem + 4096;     /* command table */
        ahw(p, 0x00, (u32)(u64)ap->clb); ahw(p, 0x04, (u32)((u64)ap->clb >> 32));
        ahw(p, 0x08, (u32)(u64)ap->fb);  ahw(p, 0x0C, (u32)((u64)ap->fb >> 32));
        ahw(p, 0x30, 0xFFFFFFFF); ahw(p, 0x10, 0xFFFFFFFF);
        ahw(p, 0x18, ahr(p, 0x18) | (1u << 4));
        ahw(p, 0x18, ahr(p, 0x18) | 1u);
        /* IDENTIFY DEVICE */
        u8 *idb = bounce;
        memset(idb, 0, 512);
        if (ahci_cmd(ap, 0xEC, 0, 0, idb, 512, 0, 0)) continue;
        u16 *w = (u16 *)idb;
        u64 sectors = (u64)w[100] | ((u64)w[101] << 16) | ((u64)w[102] << 32) | ((u64)w[103] << 48);
        if (!sectors) sectors = (u64)w[60] | ((u64)w[61] << 16);
        u32 ssz = 512;
        if ((w[106] & 0xC000) == 0x4000 && (w[106] & (1 << 12))) ssz = 2 * ((u32)w[117] | ((u32)w[118] << 16));
        if (ssz < 512 || ssz > 4096) ssz = 512;
        if (!sectors) continue;
        struct blkdev *bd = &slots[nsd];
        ksnprintf(bd->name, sizeof bd->name, "sd%c", 'a' + nsd);
        bd->sectors = sectors; bd->ssz = ssz; bd->priv = ap; bd->io = ahci_io; bd->flush = ahci_flush;
        nsd++;
        blk_register(bd);
    }
}

/* ---------------------------------------------------------------- NVMe */
struct nvme {
    volatile u8 *regs;
    u32 stride;
    u8 *asq, *acq, *isq, *icq, *prpl;
    u16 asq_t, acq_h, isq_t, icq_h;
    u8 aph, iph; /* expected completion phase bits */
    u32 nsid;
};
#define NQ 16
static u32 nvr(struct nvme *n, u32 off) { return *(volatile u32 *)(n->regs + off); }
static void nvw(struct nvme *n, u32 off, u32 v) { *(volatile u32 *)(n->regs + off) = v; }

/* submit one command on queue qid (0 = admin, 1 = io) and poll for its completion; returns the NVMe status (0 = ok) or -1 */
static int nvme_submit(struct nvme *n, int qid, u32 dw0, u32 nsid, u64 prp1, u64 prp2, u32 d10, u32 d11, u32 d12) {
    u8 *sq = qid ? n->isq : n->asq;
    u16 *tail = qid ? &n->isq_t : &n->asq_t;
    u32 *c = (u32 *)(sq + (u64)*tail * 64);
    memset(c, 0, 64);
    c[0] = dw0 | ((u32)(*tail + 1) << 16); /* CID = slot + 1 */
    c[1] = nsid;
    *(u64 *)(c + 6) = prp1; *(u64 *)(c + 8) = prp2;
    c[10] = d10; c[11] = d11; c[12] = d12;
    *tail = (u16)((*tail + 1) % NQ);
    __asm__ volatile("" ::: "memory");
    nvw(n, 0x1000 + (2 * qid) * n->stride, *tail);
    u8 *cq = qid ? n->icq : n->acq;
    u16 *head = qid ? &n->icq_h : &n->acq_h;
    u8 *ph = qid ? &n->iph : &n->aph;
    volatile u32 *e = (volatile u32 *)(cq + (u64)*head * 16);
    u64 end = uptime_us() + 8000000;
    while (((e[3] >> 16) & 1) != *ph) {
        if (uptime_us() > end) return -1;
        __asm__ volatile("pause");
    }
    u32 st = (e[3] >> 17) & 0x7FF;
    *head = (u16)((*head + 1) % NQ);
    if (*head == 0) *ph ^= 1;
    nvw(n, 0x1000 + (2 * qid + 1) * n->stride, *head);
    return (int)st;
}
static int nvme_io(struct blkdev *bd, u64 lba, u32 cnt, void *buf, int wr) {
    struct nvme *n = bd->priv;
    u64 bytes = (u64)cnt * bd->ssz;
    u64 prp1 = (u64)buf, prp2 = 0;
    u64 pages = (((u64)buf & 4095) + bytes + 4095) / 4096;
    if (pages == 2) prp2 = ((u64)buf & ~4095ULL) + 4096;
    else if (pages > 2) {
        u64 *l = (u64 *)n->prpl;
        for (u64 i = 1; i < pages; i++) l[i - 1] = ((u64)buf & ~4095ULL) + i * 4096;
        prp2 = (u64)l;
    }
    return nvme_submit(n, 1, wr ? 0x01 : 0x02, n->nsid, prp1, prp2, (u32)lba, (u32)(lba >> 32), cnt - 1) == 0 ? 0 : -1;
}
static int nvme_flush(struct blkdev *bd) { struct nvme *n = bd->priv; return nvme_submit(n, 1, 0x00, n->nsid, 0, 0, 0, 0, 0) ? -1 : 0; }
static int nnv;
static void nvme_probe(int b, int d, int f, u32 id, u32 cls) {
    (void)id;
    if ((cls >> 8) != 0x0108 || (cls & 0xFF) != 0x02) return;
    u64 base;
    if (pci_map_bar_low(b, d, f, 0, 0x4000, 0xFD800000ULL + (u64)nnv * 0x100000, &base)) return;
    static struct nvme ctrls[4];
    static struct blkdev slots[4];
    if (nnv >= 4) return;
    struct nvme *n = &ctrls[nnv];
    n->regs = (volatile u8 *)base;
    u64 cap = (u64)nvr(n, 0) | ((u64)nvr(n, 4) << 32);
    n->stride = 4u << ((cap >> 32) & 0xF);
    u32 to = (u32)((cap >> 24) & 0xFF); if (!to) to = 20;
    if ((((cap >> 48) & 0xF) > 0)) return; /* MPSMIN > 4 KiB: unsupported */
    nvw(n, 0x14, 0); /* CC.EN = 0 */
    if (wait_for((volatile u32 *)(n->regs + 0x1C), 1, 0, to * 500)) return;
    n->asq = page_alloc(); n->acq = page_alloc(); n->isq = page_alloc(); n->icq = page_alloc(); n->prpl = page_alloc();
    u8 *idbuf = page_alloc();
    if (!n->asq || !n->acq || !n->isq || !n->icq || !n->prpl || !idbuf) return;
    n->aph = n->iph = 1;
    nvw(n, 0x24, ((NQ - 1) << 16) | (NQ - 1)); /* AQA */
    nvw(n, 0x28, (u32)(u64)n->asq); nvw(n, 0x2C, (u32)((u64)n->asq >> 32));
    nvw(n, 0x30, (u32)(u64)n->acq); nvw(n, 0x34, (u32)((u64)n->acq >> 32));
    nvw(n, 0x14, (6u << 16) | (4u << 20) | 1u); /* IOSQES=64B, IOCQES=16B, MPS=4K, EN */
    if (wait_for((volatile u32 *)(n->regs + 0x1C), 1, 1, to * 500)) return;
    /* create the I/O completion queue 1 and submission queue 1 */
    if (nvme_submit(n, 0, 0x05, 0, (u64)n->icq, 0, ((NQ - 1) << 16) | 1, 1, 0)) return;
    if (nvme_submit(n, 0, 0x01, 0, (u64)n->isq, 0, ((NQ - 1) << 16) | 1, (1u << 16) | 1, 0)) return;
    /* identify namespace 1 */
    n->nsid = 1;
    if (nvme_submit(n, 0, 0x06, 1, (u64)idbuf, 0, 0, 0, 0)) return;
    u64 nsze = *(u64 *)idbuf;
    u32 fmt = idbuf[26] & 0xF;
    u32 lbads = (*(u32 *)(idbuf + 128 + 4 * fmt) >> 16) & 0xFF;
    u32 ssz = 1u << (lbads ? lbads : 9);
    if (!nsze || ssz < 512 || ssz > 4096) return;
    struct blkdev *bd = &slots[nnv];
    ksnprintf(bd->name, sizeof bd->name, "nvme%dn1", nnv);
    bd->sectors = nsze; bd->ssz = ssz; bd->priv = n; bd->io = nvme_io; bd->flush = nvme_flush;
    nnv++;
    blk_register(bd);
}

/* ---------------------------------------------------------------- init */
static void probe_all(int b, int d, int f, u32 id, u32 cls) {
    vblk_probe(b, d, f, id, cls);
    ahci_probe(b, d, f, id, cls);
    nvme_probe(b, d, f, id, cls);
}
void blk_init(void) {
    bounce = page_alloc_contig(BOUNCE / 4096);
    if (!bounce) return;
    if (g_bi->initrd_size) {
        strncpy0(initrd_dev.name, "initrd", sizeof initrd_dev.name);
        initrd_dev.sectors = (g_bi->initrd_size + 511) / 512; initrd_dev.ssz = 512; initrd_dev.ro = 1; initrd_dev.io = initrd_io;
        blk_register(&initrd_dev);
    }
    pci_scan(probe_all);
    if (nvd + nsd + nnv == 0) boot_warn("Disks: no virtio-blk, AHCI or NVMe disk found");
    (void)udelay;
}
