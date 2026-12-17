/* TinyKuznixOS - network stack internals (ethernet / ARP / IPv4 / ICMP / UDP / TCP / DHCP) */
#pragma once
#include "../tk.h"

struct nic {
    char name[8];
    u8 mac[6];
    int (*link_up)(void);
    int (*tx)(const void *frame, u32 len);
    void (*poll)(void);
};
void nic_register(struct nic *n);
void nic_offer(struct nic *n);  /* hot-pluggable NIC (USB) */
void nic_remove(struct nic *n);
s64 net_renew_syscall(void);
void net_rx(const u8 *frame, u32 len); /* called by drivers for every received ethernet frame */
void e1000_init(void);
void rtl8169_init(void);
void virtio_net_init(void);
int pci_map_bar_low(int b, int d, int f, int bar, u64 size, u64 fallback, u64 *base_out); /* identity-map a BAR (relocates BARs above 512 GiB) */

#define MSS 1460
#define RB_SZ 65536
#define SB_SZ 65536
#define NSOCK 64

enum { TCP_CLOSED, TCP_LISTEN, TCP_SYN_SENT, TCP_SYN_RCVD, TCP_ESTAB, TCP_FIN_WAIT1, TCP_FIN_WAIT2, TCP_CLOSE_WAIT,
       TCP_CLOSING, TCP_LAST_ACK, TCP_TIME_WAIT };
enum { NS_STREAM = 1, NS_DGRAM = 2, NS_RAW = 3 };

struct dgram { struct dgram *next; u32 ip; u16 port; u32 len; u8 data[]; };
struct nsock {
    int used, type, proto, st, refs, orphan;
    u32 lip, rip;
    u16 lport, rport;
    int err, shut_rd, shut_wr, bound, connected;
    /* tcp */
    u32 snd_una, snd_nxt, snd_wnd, rcv_nxt, iss, irs;
    u8 *rb, *sb;
    u32 rh, rn, sh, sn;
    u64 rto_at, tw_at, conn_at;
    int rto_tries, fin_pending, fin_sent, fin_rcvd;
    struct nsock *parent, *aq[16];
    int naq, backlog;
    /* datagram */
    struct dgram *dq, **dqt;
    int dqn;
};

struct netcfg { u32 ip, mask, gw, dns; int up; };
extern struct netcfg g_net;
extern struct nsock g_socks[NSOCK];

struct nsock *ns_alloc(int type, int proto);
void ns_close(struct nsock *s);
int ns_bind(struct nsock *s, u32 ip, u16 port);
int ns_connect(struct nsock *s, u32 ip, u16 port, int nonblock);
int ns_listen(struct nsock *s, int backlog);
struct nsock *ns_accept(struct nsock *s, int nonblock, int *err);
s64 ns_send(struct nsock *s, const void *buf, u64 n, int nonblock, u32 ip, u16 port, int have_addr);
s64 ns_recv(struct nsock *s, void *buf, u64 n, int nonblock, u32 *ip, u16 *port, int peek);
int ns_poll(struct nsock *s, int ev);
void ns_shutdown(struct nsock *s, int how);
u32 ns_unread(struct nsock *s);
void net_poll(void);
void net_init(void);
s64 sock_syscall(int nr, struct regs *r);

static inline u16 bswap16(u16 v) { return (u16)((v << 8) | (v >> 8)); }
static inline u32 bswap32(u32 v) { return (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24); }
#define htons bswap16
#define ntohs bswap16
#define htonl bswap32
#define ntohl bswap32
