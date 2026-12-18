/* TinyKuznixOS - minimal TCP/IP stack: ethernet, ARP, IPv4 (no fragmentation), ICMP echo, UDP, TCP, DHCP client, loopback */
#include "net.h"

#define ETH_IP 0x0800
#define ETH_ARP 0x0806
#define F_FIN 1
#define F_SYN 2
#define F_RST 4
#define F_PSH 8
#define F_ACK 16

struct eth { u8 dst[6], src[6]; u16 type; } __attribute__((packed));
struct arph { u16 htype, ptype; u8 hlen, plen; u16 op; u8 sha[6]; u32 spa; u8 tha[6]; u32 tpa; } __attribute__((packed));
struct iph { u8 vihl, tos; u16 len, id, frag; u8 ttl, proto; u16 csum; u32 src, dst; } __attribute__((packed));
struct udph { u16 sport, dport, len, csum; } __attribute__((packed));
struct tcph { u16 sport, dport; u32 seq, ack; u8 off, flags; u16 win, csum, urg; } __attribute__((packed));
struct icmph { u8 type, code; u16 csum, id, seq; } __attribute__((packed));

extern char io_event;
struct netcfg g_net;
struct nsock g_socks[NSOCK];
static struct nic *nic;
static u16 ip_id;
static u16 next_port = 49152;
static u64 rx_pkts, tx_pkts, rx_bytes, tx_bytes;
static const u8 bcast[6] = {255, 255, 255, 255, 255, 255};
#define SEQ_LT(a, b) ((s32)((a) - (b)) < 0)
#define SEQ_LE(a, b) ((s32)((a) - (b)) <= 0)

void nic_register(struct nic *n) { if (!nic) nic = n; }
/* Hot-pluggable NICs (USB tethering / dongles). A USB NIC offered before net_init() is used only when no PCI card was found;
 * offered later (hot-plug) it is taken when nothing else is active and `net_pending` asks userland (syscall 1011) to run DHCP. */
static struct nic *offered;
static int net_pending, net_busy;
void nic_offer(struct nic *n) {
    offered = n;
    if (!nic) { nic = n; g_net.up = 0; net_pending = 1; }
}
void nic_remove(struct nic *n) {
    if (offered == n) offered = NULL;
    if (nic == n) { nic = NULL; g_net.up = 0; g_net.ip = 0; net_pending = 0; }
}

/* ---------------- checksums ---------------- */
static u32 csum_add(u32 s, const void *d, u32 n) {
    const u8 *p = d;
    for (; n > 1; n -= 2, p += 2) s += (u32)((p[0] << 8) | p[1]);
    if (n) s += (u32)(p[0] << 8);
    return s;
}
static u16 csum_fin(u32 s) { while (s >> 16) s = (s & 0xFFFF) + (s >> 16); return htons((u16)~s); }
static u16 l4_csum(u32 src, u32 dst, u8 proto, const void *seg, u32 len) {
    u8 ph[12];
    memcpy(ph, &src, 4); memcpy(ph + 4, &dst, 4); ph[8] = 0; ph[9] = proto; ph[10] = (u8)(len >> 8); ph[11] = (u8)len;
    return csum_fin(csum_add(csum_add(0, ph, 12), seg, len));
}

/* ---------------- ethernet + ARP ---------------- */
static struct { u32 ip; u8 mac[6]; int ok; } arpc[16];
static struct { int used; u32 nh; u16 len; u8 data[1500]; } pend[4];

static void eth_send(const u8 *dst, u16 type, const void *pl, u32 len) {
    static u8 f[1514];
    if (!nic || len > 1500) return;
    struct eth *e = (struct eth *)f;
    memcpy(e->dst, dst, 6); memcpy(e->src, nic->mac, 6); e->type = htons(type);
    memcpy(f + 14, pl, len);
    u32 total = 14 + len;
    if (total < 60) { memset(f + total, 0, 60 - total); total = 60; }
    tx_pkts++; tx_bytes += total;
    nic->tx(f, total);
}
static void arp_send(u16 op, const u8 *tha, u32 tpa, const u8 *ethdst) {
    struct arph a;
    a.htype = htons(1); a.ptype = htons(ETH_IP); a.hlen = 6; a.plen = 4; a.op = htons(op);
    memcpy(a.sha, nic->mac, 6); a.spa = g_net.ip; memcpy(a.tha, tha, 6); a.tpa = tpa;
    eth_send(ethdst, ETH_ARP, &a, sizeof a);
}
static int arp_lookup(u32 ip, u8 *mac) {
    for (int i = 0; i < 16; i++) if (arpc[i].ok && arpc[i].ip == ip) { memcpy(mac, arpc[i].mac, 6); return 1; }
    return 0;
}
static void arp_learn(u32 ip, const u8 *mac) {
    int slot = -1;
    for (int i = 0; i < 16; i++) { if (arpc[i].ok && arpc[i].ip == ip) { slot = i; break; } if (!arpc[i].ok && slot < 0) slot = i; }
    if (slot < 0) slot = (int)(ip & 15);
    arpc[slot].ip = ip; arpc[slot].ok = 1; memcpy(arpc[slot].mac, mac, 6);
    for (int i = 0; i < 4; i++)
        if (pend[i].used && pend[i].nh == ip) { pend[i].used = 0; eth_send(mac, ETH_IP, pend[i].data, pend[i].len); }
}
static void arp_rx(const u8 *p, u32 len) {
    if (len < sizeof(struct arph)) return;
    const struct arph *a = (const struct arph *)p;
    if (ntohs(a->ptype) != ETH_IP || a->plen != 4) return;
    if (a->spa) arp_learn(a->spa, a->sha);
    if (ntohs(a->op) == 1 && g_net.ip && a->tpa == g_net.ip) arp_send(2, a->sha, a->spa, a->sha);
}

/* ---------------- IPv4 output (with loopback) ---------------- */
static struct { u16 len; u8 d[1500]; } lq[16];
static int lq_h, lq_n;

static void ip_send(u32 src, u32 dst, u8 proto, const u8 *pl, u32 len) {
    static u8 pkt[1500];
    if (len + 20 > 1500) return;
    struct iph *h = (struct iph *)pkt;
    int loop = (dst & 0xFF) == 127 || (g_net.ip && dst == g_net.ip);
    h->vihl = 0x45; h->tos = 0; h->len = htons((u16)(len + 20)); h->id = htons(ip_id++); h->frag = htons(0x4000);
    h->ttl = 64; h->proto = proto; h->csum = 0;
    h->src = src ? src : ((dst & 0xFF) == 127 ? dst : g_net.ip);
    h->dst = dst;
    h->csum = csum_fin(csum_add(0, h, 20));
    memcpy(pkt + 20, pl, len);
    if (loop) {
        if (lq_n < 16) { int i = (lq_h + lq_n++) & 15; lq[i].len = (u16)(len + 20); memcpy(lq[i].d, pkt, len + 20); }
        return;
    }
    if (!nic) return;
    u8 mac[6];
    int bc = dst == 0xFFFFFFFFu || (g_net.mask && g_net.ip && dst == (g_net.ip | ~g_net.mask));
    if (bc) { eth_send(bcast, ETH_IP, pkt, len + 20); return; }
    u32 nh = (g_net.mask && ((dst ^ g_net.ip) & g_net.mask) == 0) || !g_net.gw ? dst : g_net.gw;
    if (arp_lookup(nh, mac)) { eth_send(mac, ETH_IP, pkt, len + 20); return; }
    for (int i = 0; i < 4; i++)
        if (!pend[i].used) { pend[i].used = 1; pend[i].nh = nh; pend[i].len = (u16)(len + 20); memcpy(pend[i].data, pkt, len + 20); break; }
    arp_send(1, (const u8[6]){0, 0, 0, 0, 0, 0}, nh, bcast);
}

/* ---------------- datagram queues ---------------- */
static void dq_push(struct nsock *s, u32 ip, u16 port, const void *d, u32 len) {
    if (s->dqn >= 64) return;
    struct dgram *g = kmalloc(sizeof *g + len);
    if (!g) return;
    g->next = NULL; g->ip = ip; g->port = port; g->len = len; memcpy(g->data, d, len);
    if (!s->dqt) s->dqt = &s->dq;
    *s->dqt = g; s->dqt = &g->next; s->dqn++;
    wake_chan(&io_event);
}

/* ---------------- DHCP (client side, used at boot) ---------------- */
static struct { int active; u32 xid; int got; u32 yi, mask, gw, dns, server; u8 type; } dh;
static void dhcp_rx(const u8 *p, u32 len) {
    if (len < 240 || p[0] != 2 || memcmp(p + 4, &dh.xid, 4)) return;
    if (p[236] != 0x63 || p[237] != 0x82 || p[238] != 0x53 || p[239] != 0x63) return;
    memcpy(&dh.yi, p + 16, 4);
    for (u32 i = 240; i + 1 < len && p[i] != 255;) {
        if (p[i] == 0) { i++; continue; }
        u8 t = p[i], l = p[i + 1];
        if (i + 2 + l > len) break;
        if (t == 53) dh.type = p[i + 2];
        else if (t == 1 && l >= 4) memcpy(&dh.mask, p + i + 2, 4);
        else if (t == 3 && l >= 4) memcpy(&dh.gw, p + i + 2, 4);
        else if (t == 6 && l >= 4) memcpy(&dh.dns, p + i + 2, 4);
        else if (t == 54 && l >= 4) memcpy(&dh.server, p + i + 2, 4);
        i += 2 + l;
    }
    dh.got = 1;
}
static void dhcp_send(u8 type, u32 reqip, u32 server) {
    u8 b[300];
    memset(b, 0, sizeof b);
    b[0] = 1; b[1] = 1; b[2] = 6;
    memcpy(b + 4, &dh.xid, 4);
    b[10] = 0x80; /* broadcast flag */
    memcpy(b + 28, nic->mac, 6);
    b[236] = 0x63; b[237] = 0x82; b[238] = 0x53; b[239] = 0x63;
    u32 o = 240;
    b[o++] = 53; b[o++] = 1; b[o++] = type;
    if (reqip) { b[o++] = 50; b[o++] = 4; memcpy(b + o, &reqip, 4); o += 4; }
    if (server) { b[o++] = 54; b[o++] = 4; memcpy(b + o, &server, 4); o += 4; }
    b[o++] = 55; b[o++] = 3; b[o++] = 1; b[o++] = 3; b[o++] = 6;
    b[o++] = 255;
    u8 u[8 + 300];
    struct udph *h = (struct udph *)u;
    h->sport = htons(68); h->dport = htons(67); h->len = htons((u16)(8 + o)); h->csum = 0;
    memcpy(u + 8, b, o);
    ip_send(0, 0xFFFFFFFFu, 17, u, 8 + o);
}

/* ---------------- ICMP ---------------- */
static void icmp_rx(u32 src, const u8 *ip, const u8 *p, u32 len) {
    if (len < 8) return;
    const struct icmph *h = (const struct icmph *)p;
    if (h->type == 8) {
        u8 r[1480];
        if (len > sizeof r) return;
        memcpy(r, p, len);
        ((struct icmph *)r)->type = 0; ((struct icmph *)r)->csum = 0;
        ((struct icmph *)r)->csum = csum_fin(csum_add(0, r, len));
        ip_send(0, src, 1, r, len);
        return;
    }
    for (int i = 0; i < NSOCK; i++) {
        struct nsock *s = &g_socks[i];
        if (!s->used || s->proto != 1) continue;
        if (s->type == NS_RAW) dq_push(s, src, 0, ip, (u32)ntohs(((const struct iph *)ip)->len));
        else if (s->type == NS_DGRAM && h->type == 0 && ntohs(h->id) == s->lport) dq_push(s, src, 0, p, len);
    }
}

/* ---------------- UDP ---------------- */
static void udp_rx(u32 src, u32 dst, const u8 *p, u32 len) {
    if (len < 8) return;
    const struct udph *h = (const struct udph *)p;
    u32 ul = ntohs(h->len);
    if (ul < 8 || ul > len) return;
    u16 dport = ntohs(h->dport);
    if (dh.active && dport == 68) { dhcp_rx(p + 8, ul - 8); return; }
    for (int i = 0; i < NSOCK; i++) {
        struct nsock *s = &g_socks[i];
        if (!s->used || s->type != NS_DGRAM || (s->proto != 0 && s->proto != 17) || s->lport != dport) continue;
        if (s->lip && s->lip != dst && dst != 0xFFFFFFFFu) continue;
        if (s->connected && (s->rip != src || s->rport != ntohs(h->sport))) continue;
        dq_push(s, src, ntohs(h->sport), p + 8, ul - 8);
        return;
    }
}

/* ---------------- TCP ---------------- */
static void tcp_seg(struct nsock *s, u8 flags, u32 seq, u32 ack, const u8 *data, u32 len) {
    u8 b[20 + 4 + MSS];
    struct tcph *h = (struct tcph *)b;
    u32 hl = (flags & F_SYN) ? 24 : 20;
    h->sport = htons(s->lport); h->dport = htons(s->rport);
    h->seq = htonl(seq); h->ack = htonl(ack);
    h->off = (u8)((hl / 4) << 4); h->flags = flags;
    u32 free_ = RB_SZ - s->rn;
    h->win = htons((u16)(free_ > 65535 ? 65535 : free_));
    h->csum = 0; h->urg = 0;
    if (flags & F_SYN) { b[20] = 2; b[21] = 4; b[22] = MSS >> 8; b[23] = MSS & 0xFF; }
    if (len) memcpy(b + hl, data, len);
    h->csum = l4_csum(s->lip, s->rip, 6, b, hl + len);
    ip_send(s->lip, s->rip, 6, b, hl + len);
}
static void tcp_rst(u32 src, u32 dst, const struct tcph *in, u32 dlen) {
    u8 b[20];
    struct tcph *h = (struct tcph *)b;
    h->sport = in->dport; h->dport = in->sport; h->off = 5 << 4; h->win = 0; h->csum = 0; h->urg = 0;
    if (in->flags & F_ACK) { h->seq = in->ack; h->ack = 0; h->flags = F_RST; }
    else { h->seq = 0; h->ack = htonl(ntohl(in->seq) + dlen + ((in->flags & F_SYN) ? 1 : 0) + ((in->flags & F_FIN) ? 1 : 0)); h->flags = F_RST | F_ACK; }
    h->csum = l4_csum(dst, src, 6, b, 20);
    ip_send(dst, src, 6, b, 20);
}
static void rto_arm(struct nsock *s) {
    u64 ms = 300ULL << (s->rto_tries > 5 ? 5 : s->rto_tries);
    s->rto_at = uptime_us() + ms * 1000;
}
static void tcp_output(struct nsock *s) {
    if (s->st != TCP_ESTAB && s->st != TCP_CLOSE_WAIT && s->st != TCP_FIN_WAIT1 && s->st != TCP_LAST_ACK && s->st != TCP_CLOSING) return;
    for (;;) {
        u32 inflight = s->snd_nxt - s->snd_una - (s->fin_sent ? 1 : 0);
        u32 unsent = s->sn > inflight ? s->sn - inflight : 0;
        u32 win = s->snd_wnd > inflight ? s->snd_wnd - inflight : 0;
        u32 len = unsent < win ? unsent : win;
        if (len > MSS) len = MSS;
        if (!len || s->fin_sent) break;
        u8 tmp[MSS];
        u32 pos = (s->sh + inflight) % SB_SZ;
        for (u32 i = 0; i < len; i++) tmp[i] = s->sb[(pos + i) % SB_SZ];
        tcp_seg(s, F_ACK | F_PSH, s->snd_nxt, s->rcv_nxt, tmp, len);
        s->snd_nxt += len;
        if (!s->rto_at) rto_arm(s);
    }
    u32 inflight = s->snd_nxt - s->snd_una - (s->fin_sent ? 1 : 0);
    if (s->fin_pending && !s->fin_sent && s->sn <= inflight) {
        tcp_seg(s, F_FIN | F_ACK, s->snd_nxt, s->rcv_nxt, NULL, 0);
        s->snd_nxt++; s->fin_sent = 1;
        if (s->st == TCP_ESTAB) s->st = TCP_FIN_WAIT1;
        else if (s->st == TCP_CLOSE_WAIT) s->st = TCP_LAST_ACK;
        if (!s->rto_at) rto_arm(s);
    } else if (s->sn > inflight && !s->snd_wnd && !s->rto_at) s->rto_at = uptime_us() + 500000; /* persist timer */
}
static void ns_free(struct nsock *s) {
    while (s->dq) { struct dgram *g = s->dq; s->dq = g->next; kfree(g); }
    kfree(s->rb); kfree(s->sb);
    memset(s, 0, sizeof *s);
}
static void tcp_dead(struct nsock *s, int err) {
    if (err && !s->err) s->err = err;
    s->st = TCP_CLOSED; s->rto_at = 0;
    if (s->orphan) ns_free(s);
    wake_chan(&io_event);
}
static void tcp_rx(u32 src, u32 dst, u8 *seg, u32 len) {
    if (len < 20) return;
    struct tcph *h = (struct tcph *)seg;
    u32 off = (u32)(h->off >> 4) * 4;
    if (off < 20 || off > len) return;
    if (l4_csum(src, dst, 6, seg, len) != 0 && ((src & 0xFF) != 127)) return;
    u8 fl = h->flags;
    u32 seq = ntohl(h->seq), ack = ntohl(h->ack), dlen = len - off, win = ntohs(h->win);
    u8 *data = seg + off;
    u16 sp = ntohs(h->sport), dp = ntohs(h->dport);
    struct nsock *s = NULL, *lis = NULL;
    for (int i = 0; i < NSOCK; i++) {
        struct nsock *c = &g_socks[i];
        if (!c->used || c->type != NS_STREAM || c->lport != dp) continue;
        if (c->st == TCP_LISTEN) { if (!c->lip || c->lip == dst) lis = c; continue; }
        if (c->st != TCP_CLOSED && c->rport == sp && c->rip == src) { s = c; break; }
    }
    if (!s && lis && (fl & F_SYN) && !(fl & (F_ACK | F_RST))) {
        int pending = lis->naq;
        for (int i = 0; i < NSOCK; i++) if (g_socks[i].used && g_socks[i].parent == lis && g_socks[i].st == TCP_SYN_RCVD) pending++;
        if (pending >= lis->backlog) return;
        struct nsock *c = ns_alloc(NS_STREAM, 6);
        if (!c) return;
        c->lip = dst; c->rip = src; c->lport = dp; c->rport = sp; c->bound = 1; c->connected = 1;
        c->irs = seq; c->rcv_nxt = seq + 1; c->iss = (u32)tk_rand(); c->snd_una = c->iss; c->snd_nxt = c->iss + 1;
        c->snd_wnd = win; c->st = TCP_SYN_RCVD; c->parent = lis; c->orphan = 0;
        tcp_seg(c, F_SYN | F_ACK, c->iss, c->rcv_nxt, NULL, 0);
        rto_arm(c);
        return;
    }
    if (!s) { if (!(fl & F_RST)) tcp_rst(src, dst, h, dlen); return; }
    if (fl & F_RST) {
        if (s->st == TCP_SYN_SENT && !(fl & F_ACK)) return;
        tcp_dead(s, s->st == TCP_SYN_SENT ? ECONNREFUSED : ECONNRESET);
        return;
    }
    if (s->st == TCP_SYN_SENT) {
        if ((fl & (F_SYN | F_ACK)) == (F_SYN | F_ACK) && ack == s->iss + 1) {
            s->irs = seq; s->rcv_nxt = seq + 1; s->snd_una = ack; s->snd_wnd = win; s->st = TCP_ESTAB; s->rto_at = 0; s->rto_tries = 0;
            tcp_seg(s, F_ACK, s->snd_nxt, s->rcv_nxt, NULL, 0);
            wake_chan(&io_event);
        }
        return;
    }
    if (s->st == TCP_SYN_RCVD) {
        if (fl & F_SYN) { tcp_seg(s, F_SYN | F_ACK, s->iss, s->rcv_nxt, NULL, 0); return; }
        if (!(fl & F_ACK) || ack != s->iss + 1) return;
        s->snd_una = ack; s->snd_wnd = win; s->st = TCP_ESTAB; s->rto_at = 0; s->rto_tries = 0;
        if (s->parent && s->parent->used && s->parent->st == TCP_LISTEN && s->parent->naq < 16) { s->parent->aq[s->parent->naq++] = s; s->orphan = 0; }
        else { s->orphan = 1; s->fin_pending = 1; }
        wake_chan(&io_event);
    }
    if (s->st == TCP_CLOSED || s->st == TCP_LISTEN) return;
    int need_ack = 0;
    if (fl & F_ACK) {
        if (SEQ_LT(s->snd_una, ack) && SEQ_LE(ack, s->snd_nxt)) {
            u32 acked = ack - s->snd_una;
            int fin_acked = 0;
            if (s->fin_sent && ack == s->snd_nxt) { fin_acked = 1; acked--; }
            if (acked > s->sn) acked = s->sn;
            s->sh = (s->sh + acked) % SB_SZ; s->sn -= acked; s->snd_una = ack;
            s->rto_tries = 0;
            if (s->snd_una == s->snd_nxt) s->rto_at = 0; else rto_arm(s);
            if (fin_acked) {
                if (s->st == TCP_FIN_WAIT1) s->st = s->fin_rcvd ? TCP_TIME_WAIT : TCP_FIN_WAIT2;
                else if (s->st == TCP_CLOSING) s->st = TCP_TIME_WAIT;
                else if (s->st == TCP_LAST_ACK) { tcp_dead(s, 0); return; }
                if (s->st == TCP_TIME_WAIT) s->tw_at = uptime_us() + 1000000;
            }
            wake_chan(&io_event);
        }
        s->snd_wnd = win;
        if (win && s->rto_at && s->snd_una == s->snd_nxt) s->rto_at = 0;
    }
    if (dlen || (fl & F_FIN)) {
        if (seq == s->rcv_nxt && (s->st == TCP_ESTAB || s->st == TCP_FIN_WAIT1 || s->st == TCP_FIN_WAIT2)) {
            u32 take = dlen, space = RB_SZ - s->rn;
            if (s->orphan || s->shut_rd) take = dlen; /* discard but acknowledge */
            else if (take > space) take = space;
            if (!s->orphan && !s->shut_rd) {
                for (u32 i = 0; i < take; i++) s->rb[(s->rh + s->rn + i) % RB_SZ] = data[i];
                s->rn += take;
            }
            s->rcv_nxt += take;
            if ((fl & F_FIN) && take == dlen) {
                s->rcv_nxt++; s->fin_rcvd = 1;
                if (s->st == TCP_ESTAB) s->st = TCP_CLOSE_WAIT;
                else if (s->st == TCP_FIN_WAIT1) s->st = TCP_CLOSING;
                else if (s->st == TCP_FIN_WAIT2) { s->st = TCP_TIME_WAIT; s->tw_at = uptime_us() + 1000000; }
            }
            need_ack = 1;
            wake_chan(&io_event);
        } else if (dlen || (fl & F_FIN)) need_ack = 1; /* out of order or duplicate: re-ACK */
    }
    if (need_ack) tcp_seg(s, F_ACK, s->snd_nxt, s->rcv_nxt, NULL, 0);
    tcp_output(s);
}
static void tcp_timers(u64 now) {
    for (int i = 0; i < NSOCK; i++) {
        struct nsock *s = &g_socks[i];
        if (!s->used || s->type != NS_STREAM) continue;
        if (s->st == TCP_TIME_WAIT && now >= s->tw_at) { tcp_dead(s, 0); continue; }
        if (!s->rto_at || now < s->rto_at) continue;
        if (++s->rto_tries > 8) { tcp_dead(s, ETIMEDOUT); continue; }
        rto_arm(s);
        if (s->st == TCP_SYN_SENT) tcp_seg(s, F_SYN, s->iss, 0, NULL, 0);
        else if (s->st == TCP_SYN_RCVD) tcp_seg(s, F_SYN | F_ACK, s->iss, s->rcv_nxt, NULL, 0);
        else {
            s->snd_nxt = s->snd_una;
            if (s->fin_sent) { s->fin_sent = 0; if (s->st == TCP_FIN_WAIT1) s->st = TCP_ESTAB; else if (s->st == TCP_LAST_ACK) s->st = TCP_CLOSE_WAIT; }
            if (!s->snd_wnd) s->snd_wnd = 1;
            tcp_output(s);
        }
    }
}

/* ---------------- receive path ---------------- */
static void ip_rx(const u8 *p, u32 len) {
    if (len < 20) return;
    const struct iph *h = (const struct iph *)p;
    u32 hl = (u32)(h->vihl & 15) * 4, tl = ntohs(h->len);
    if ((h->vihl >> 4) != 4 || hl < 20 || tl > len || tl < hl) return;
    if (ntohs(h->frag) & 0x3FFF) return; /* fragments are not reassembled */
    u32 dst = h->dst, src = h->src;
    int mine = dst == g_net.ip || dst == 0xFFFFFFFFu || (dst & 0xFF) == 127 || (g_net.mask && g_net.ip && dst == (g_net.ip | ~g_net.mask));
    if (!mine && !(g_net.ip == 0 && h->proto == 17)) return;
    u8 *pl = (u8 *)p + hl;
    u32 pll = tl - hl;
    if (h->proto == 1) icmp_rx(src, p, pl, pll);
    else if (h->proto == 17) udp_rx(src, dst, pl, pll);
    else if (h->proto == 6) tcp_rx(src, dst, pl, pll);
}
void net_rx(const u8 *f, u32 len) {
    if (len < 14) return;
    rx_pkts++; rx_bytes += len;
    const struct eth *e = (const struct eth *)f;
    u16 t = ntohs(e->type);
    if (t == ETH_ARP) arp_rx(f + 14, len - 14);
    else if (t == ETH_IP) ip_rx(f + 14, len - 14);
}
void net_poll(void) {
    if (nic) nic->poll();
    while (lq_n) {
        static u8 tmp[1500];
        int i = lq_h; u16 l = lq[i].len;
        memcpy(tmp, lq[i].d, l);
        lq_h = (lq_h + 1) & 15; lq_n--;
        ip_rx(tmp, l);
    }
    if (g_net.up || nic) tcp_timers(uptime_us());
}
static void net_spin(u64 ms) { u64 end = uptime_us() + ms * 1000; while (uptime_us() < end) { net_poll(); __asm__ volatile("pause"); } }

/* ---------------- configuration / boot ---------------- */
static void put_file(const char *path, const char *text) {
    struct inode *dir; char name[64];
    if (vfs_lookup_parent(vfs_root(), path, &dir, name)) return;
    struct inode *f = vfs_find_child(dir, name);
    if (f) { iget(f); ino_truncate(f, 0); }
    else { f = vfs_new_inode(S_IFREG | 0644); if (!f) { iput(dir); return; } vfs_link_child(dir, name, f); }
    ino_write(f, 0, text, strlen(text));
    iput(f); iput(dir);
}
static void ipstr(char *o, u32 ip) { u8 *b = (u8 *)&ip; ksnprintf(o, 20, "%d.%d.%d.%d", b[0], b[1], b[2], b[3]); }

static int dhcp_run(void) {
    dh.active = 1;
    dh.xid = (u32)tk_rand();
    for (int attempt = 0; attempt < 3; attempt++) {
        dh.got = 0; dh.type = 0;
        dhcp_send(1, 0, 0);
        for (int i = 0; i < 1500 && !(dh.got && dh.type == 2); i++) net_spin(1);
        if (!(dh.got && dh.type == 2)) continue;
        u32 yi = dh.yi, srv = dh.server;
        dh.got = 0;
        dhcp_send(3, yi, srv);
        for (int i = 0; i < 1500 && !(dh.got && dh.type == 5); i++) net_spin(1);
        if (dh.got && dh.type == 5) {
            g_net.ip = dh.yi; g_net.mask = dh.mask ? dh.mask : htonl(0xFFFFFF00u); g_net.gw = dh.gw; g_net.dns = dh.dns ? dh.dns : dh.gw;
            dh.active = 0;
            return 1;
        }
    }
    dh.active = 0;
    return 0;
}

static void net_configure(void) {
    if (nic->link_up) for (int i = 0; i < 3000 && !nic->link_up(); i++) net_spin(1);
    int dhcp = dhcp_run();
    if (!dhcp) {
        g_net.ip = htonl(0x0A00020FU); g_net.mask = htonl(0xFFFFFF00U); g_net.gw = htonl(0x0A000202U); g_net.dns = htonl(0x0A000203U);
        boot_warn("Network: DHCP failed, using static QEMU defaults");
    }
    g_net.up = 1;
    if (g_net.gw) { arp_send(1, (const u8[6]){0, 0, 0, 0, 0, 0}, g_net.gw, bcast); net_spin(50); }
    char a[20], m[20], g[20], d[20], buf[96];
    ipstr(a, g_net.ip); ipstr(m, g_net.mask); ipstr(g, g_net.gw); ipstr(d, g_net.dns);
    ksnprintf(buf, sizeof buf, "nameserver %s\n", d);
    put_file("/etc/resolv.conf", buf);
    put_file("/etc/hosts", "127.0.0.1 localhost\n");
    boot_ok("Network: %s %s mask %s gw %s (%s)", nic->name, a, m, g, dhcp ? "DHCP" : "static");
}

void net_init(void) {
#if CONFIG_DRV_VIRTIO_NET
    virtio_net_init();
#endif
#if CONFIG_DRV_E1000
    e1000_init();
#endif
#if CONFIG_DRV_RTL8169
    rtl8169_init();
#endif
    if (!nic) { boot_warn("Network: no supported network card (virtio-net, e1000, RTL8169, USB tethering)"); return; }
    net_pending = 0;
    net_configure();
}

/* extension syscall 1011: net_renew - (re)run DHCP on the current NIC, e.g. after plugging in a phone. Returns 0 = configured. */
s64 net_renew_syscall(void) {
    if (!nic) return -19; /* ENODEV */
    if (net_busy) return -16; /* EBUSY */
    net_busy = 1; net_pending = 0; g_net.up = 0;
    net_configure();
    net_busy = 0;
    return 0;
}

/* extension syscall 1006: net_info */
struct net_info { u8 mac[6]; u8 up; u8 pending; u32 ip, mask, gw, dns; char name[8]; u64 rx_pkts, tx_pkts, rx_bytes, tx_bytes; };
s64 net_info_syscall(u64 uptr) {
    struct net_info i;
    memset(&i, 0, sizeof i);
    if (nic) { memcpy(i.mac, nic->mac, 6); memcpy(i.name, nic->name, 8); }
    i.up = (u8)g_net.up; i.pending = (u8)net_pending; i.ip = g_net.ip; i.mask = g_net.mask; i.gw = g_net.gw; i.dns = g_net.dns;
    i.rx_pkts = rx_pkts; i.tx_pkts = tx_pkts; i.rx_bytes = rx_bytes; i.tx_bytes = tx_bytes;
    return copy_to_user(uptr, &i, sizeof i);
}

/* ================= socket-level operations ================= */
struct nsock *ns_alloc(int type, int proto) {
    for (int i = 0; i < NSOCK; i++) {
        struct nsock *s = &g_socks[i];
        if (s->used) continue;
        memset(s, 0, sizeof *s);
        if (type == NS_STREAM) {
            s->rb = kmalloc(RB_SZ); s->sb = kmalloc(SB_SZ);
            if (!s->rb || !s->sb) { kfree(s->rb); kfree(s->sb); s->rb = s->sb = NULL; return NULL; }
        }
        s->used = 1; s->type = type; s->proto = proto; s->st = TCP_CLOSED; s->dqt = &s->dq; s->refs = 1;
        return s;
    }
    return NULL;
}
static u16 alloc_port(void) {
    for (int t = 0; t < 16384; t++) {
        u16 p = next_port++;
        if (next_port < 49152) next_port = 49152;
        int used = 0;
        for (int i = 0; i < NSOCK; i++) if (g_socks[i].used && g_socks[i].lport == p) used = 1;
        if (!used) return p;
    }
    return 0;
}
int ns_bind(struct nsock *s, u32 ip, u16 port) {
    if (s->bound) return -EINVAL;
    if (ip && ip != g_net.ip && (ip & 0xFF) != 127) return -EADDRNOTAVAIL;
    if (!port) port = alloc_port();
    else for (int i = 0; i < NSOCK; i++) {
        struct nsock *o = &g_socks[i];
        if (o != s && o->used && o->type == s->type && o->lport == port && (o->st == TCP_LISTEN || o->type != NS_STREAM || o->st != TCP_TIME_WAIT)) return -EADDRINUSE;
    }
    s->lip = ip; s->lport = port; s->bound = 1;
    return 0;
}
int ns_listen(struct nsock *s, int backlog) {
    if (s->type != NS_STREAM || s->st != TCP_CLOSED) return -EINVAL;
    if (!s->bound) { int r = ns_bind(s, 0, 0); if (r) return r; }
    s->st = TCP_LISTEN; s->backlog = backlog < 1 ? 1 : backlog > 16 ? 16 : backlog;
    return 0;
}
static int wait_io(void) {
    if (signal_pending(current)) return -ERESTARTSYS;
    sleep_on(&io_event);
    return 0;
}
int ns_connect(struct nsock *s, u32 ip, u16 port, int nonblock) {
    if (!g_net.up && (ip & 0xFF) != 127) return -ENETUNREACH;
    if (s->type != NS_STREAM) {
        if (!s->bound) { int r = ns_bind(s, 0, 0); if (r) return r; }
        s->rip = ip; s->rport = port; s->connected = 1;
        return 0;
    }
    if (s->st == TCP_ESTAB) return -EISCONN;
    if (s->st == TCP_SYN_SENT) return nonblock ? -EALREADY : 0;
    if (s->st != TCP_CLOSED) return -EINVAL;
    if (!s->bound) { int r = ns_bind(s, 0, 0); if (r) return r; }
    s->rip = ip; s->rport = port; s->connected = 1;
    s->lip = (ip & 0xFF) == 127 ? ip : g_net.ip;
    s->iss = (u32)tk_rand(); s->snd_una = s->iss; s->snd_nxt = s->iss + 1; s->snd_wnd = 0; s->err = 0;
    s->st = TCP_SYN_SENT; s->rto_tries = 0;
    tcp_seg(s, F_SYN, s->iss, 0, NULL, 0);
    rto_arm(s);
    if (nonblock) return -EINPROGRESS;
    for (;;) {
        if (s->st == TCP_ESTAB) return 0;
        if (s->st == TCP_CLOSED) { int e = s->err ? s->err : ECONNREFUSED; s->err = 0; return -e; }
        int r = wait_io();
        if (r) return r;
    }
}
struct nsock *ns_accept(struct nsock *s, int nonblock, int *err) {
    if (s->type != NS_STREAM || s->st != TCP_LISTEN) { *err = -EINVAL; return NULL; }
    for (;;) {
        if (s->naq) {
            struct nsock *c = s->aq[0];
            for (int i = 1; i < s->naq; i++) s->aq[i - 1] = s->aq[i];
            s->naq--; c->parent = NULL;
            return c;
        }
        if (nonblock) { *err = -EAGAIN; return NULL; }
        int r = wait_io();
        if (r) { *err = r; return NULL; }
    }
}
s64 ns_send(struct nsock *s, const void *buf, u64 n, int nonblock, u32 ip, u16 port, int have_addr) {
    const u8 *b = buf;
    if (s->type == NS_STREAM) {
        u64 done = 0;
        if (s->st == TCP_SYN_SENT || s->st == TCP_SYN_RCVD) {
            while (s->st == TCP_SYN_SENT || s->st == TCP_SYN_RCVD) { if (nonblock) return -EAGAIN; int r = wait_io(); if (r) return r; }
        }
        while (done < n) {
            if (s->err) { int e = s->err; s->err = 0; return done ? (s64)done : -e; }
            if ((s->st != TCP_ESTAB && s->st != TCP_CLOSE_WAIT) || s->shut_wr) {
                if (s->st == TCP_CLOSED && !s->shut_wr) return done ? (s64)done : -ENOTCONN;
                send_signal(current, SIGPIPE);
                return done ? (s64)done : -EPIPE;
            }
            u32 space = SB_SZ - s->sn;
            if (!space) {
                tcp_output(s);
                if (nonblock) return done ? (s64)done : -EAGAIN;
                int r = wait_io();
                if (r) return done ? (s64)done : r;
                continue;
            }
            u32 c = (u32)(n - done < space ? n - done : space);
            for (u32 i = 0; i < c; i++) s->sb[(s->sh + s->sn + i) % SB_SZ] = b[done + i];
            s->sn += c; done += c;
            tcp_output(s);
        }
        return (s64)done;
    }
    /* datagram / raw */
    if (!have_addr) { if (!s->connected) return -EDESTADDRREQ; ip = s->rip; port = s->rport; }
    if (!g_net.up && (ip & 0xFF) != 127) return -ENETUNREACH;
    if (!s->bound) { int r = ns_bind(s, 0, 0); if (r) return r; }
    if (n > 1472) return -EMSGSIZE;
    u8 pkt[1500];
    if (s->proto == 1) {
        if (n < 8) return -EINVAL;
        memcpy(pkt, b, n);
        struct icmph *h = (struct icmph *)pkt;
        if (s->type == NS_DGRAM) h->id = htons(s->lport);
        h->csum = 0; h->csum = csum_fin(csum_add(0, pkt, (u32)n));
        ip_send(s->lip, ip, 1, pkt, (u32)n);
        return (s64)n;
    }
    struct udph *h = (struct udph *)pkt;
    h->sport = htons(s->lport); h->dport = htons(port); h->len = htons((u16)(8 + n)); h->csum = 0;
    memcpy(pkt + 8, b, n);
    u32 src = s->lip ? s->lip : ((ip & 0xFF) == 127 ? ip : g_net.ip);
    h->csum = l4_csum(src, ip, 17, pkt, (u32)(8 + n));
    if (!h->csum) h->csum = 0xFFFF;
    ip_send(src, ip, 17, pkt, (u32)(8 + n));
    return (s64)n;
}
s64 ns_recv(struct nsock *s, void *buf, u64 n, int nonblock, u32 *ip, u16 *port, int peek) {
    u8 *o = buf;
    if (s->type == NS_STREAM) {
        for (;;) {
            if (s->rn) {
                u32 c = (u32)(n < s->rn ? n : s->rn);
                for (u32 i = 0; i < c; i++) o[i] = s->rb[(s->rh + i) % RB_SZ];
                if (!peek) {
                    u32 before = RB_SZ - s->rn;
                    s->rh = (s->rh + c) % RB_SZ; s->rn -= c;
                    if (before < MSS && RB_SZ - s->rn >= MSS && s->st != TCP_CLOSED) tcp_seg(s, F_ACK, s->snd_nxt, s->rcv_nxt, NULL, 0);
                }
                if (ip) *ip = s->rip;
                if (port) *port = s->rport;
                return c;
            }
            if (s->err) { int e = s->err; s->err = 0; return -e; }
            if (s->fin_rcvd || s->st == TCP_CLOSED || s->shut_rd) return s->st == TCP_CLOSED && !s->connected ? -ENOTCONN : 0;
            if (s->st == TCP_LISTEN) return -ENOTCONN;
            if (nonblock) return -EAGAIN;
            int r = wait_io();
            if (r) return r;
        }
    }
    for (;;) {
        struct dgram *g = s->dq;
        if (g) {
            u32 c = (u32)(n < g->len ? n : g->len);
            memcpy(o, g->data, c);
            if (ip) *ip = g->ip;
            if (port) *port = g->port;
            if (!peek) { s->dq = g->next; if (!s->dq) s->dqt = &s->dq; s->dqn--; kfree(g); }
            return c;
        }
        if (nonblock) return -EAGAIN;
        int r = wait_io();
        if (r) return r;
    }
}
u32 ns_unread(struct nsock *s) { return s->type == NS_STREAM ? s->rn : (s->dq ? s->dq->len : 0); }
int ns_poll(struct nsock *s, int ev) {
    int r = 0;
    if (s->type == NS_STREAM) {
        if (s->st == TCP_LISTEN) { if (s->naq) r |= 1; }
        else {
            if (s->rn || s->fin_rcvd || s->shut_rd) r |= 1;
            if ((s->st == TCP_ESTAB || s->st == TCP_CLOSE_WAIT) && SB_SZ - s->sn >= MSS && !s->shut_wr) r |= 4;
            if (s->st == TCP_CLOSED) r |= 0x10 | 1;
            if (s->err) r |= 8 | 1 | 4;
        }
    } else r = (s->dq ? 1 : 0) | 4;
    return r & (ev | 8 | 0x10);
}
void ns_shutdown(struct nsock *s, int how) {
    if (how == 0 || how == 2) s->shut_rd = 1;
    if ((how == 1 || how == 2) && s->type == NS_STREAM) { s->shut_wr = 1; s->fin_pending = 1; tcp_output(s); }
    wake_chan(&io_event);
}
void ns_close(struct nsock *s) {
    if (!s || !s->used) return;
    if (s->type != NS_STREAM) { ns_free(s); return; }
    if (s->st == TCP_LISTEN) {
        for (int i = 0; i < s->naq; i++) { struct nsock *c = s->aq[i]; c->parent = NULL; c->orphan = 1; c->fin_pending = 1; tcp_output(c); }
        for (int i = 0; i < NSOCK; i++) if (g_socks[i].used && g_socks[i].parent == s) { g_socks[i].parent = NULL; g_socks[i].orphan = 1; }
        ns_free(s); return;
    }
    if (s->st == TCP_CLOSED || s->st == TCP_SYN_SENT) { ns_free(s); return; }
    s->orphan = 1; s->fin_pending = 1;
    if (s->st == TCP_SYN_RCVD) return;
    tcp_output(s);
}
