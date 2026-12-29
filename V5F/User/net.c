/*
 * net.c - minimal IPv4 stack for the V5F (see net.h).
 */
#include <string.h>
#include "debug.h"
#include "net.h"
#include "systime.h"

net_cfg_t g_net;
uint8_t g_net_diag;                 /* console Eg1: log IGMP */

/* ------------------------------------------------------------------ helpers */
static inline uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static inline uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static inline void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

static uint32_t csum_add(uint32_t s, const uint8_t *p, uint32_t n)
{
    for (; n > 1; n -= 2, p += 2) s += (uint32_t)(p[0] << 8 | p[1]);
    if (n) s += (uint32_t)p[0] << 8;
    return s;
}
static uint16_t csum_fold(uint32_t s)
{
    while (s >> 16) s = (s & 0xFFFF) + (s >> 16);
    return (uint16_t)~s;
}

const char *Net_IpStr(uint32_t ip)
{
    static char b[4][16];
    static int k;
    char *s = b[k++ & 3];
    sprintf(s, "%lu.%lu.%lu.%lu", (unsigned long)(ip >> 24), (unsigned long)(ip >> 16 & 255),
            (unsigned long)(ip >> 8 & 255), (unsigned long)(ip & 255));
    return s;
}

static uint32_t s_rand;
static uint32_t rnd(void) { s_rand = s_rand * 1664525u + 1013904223u + Sys_Ticks(); return s_rand >> 8; }

static uint32_t s_addr_seq;
uint32_t Net_AddrSeq(void) { return s_addr_seq; }
int Net_Ready(void) { return Eth_LinkUp() && g_net.ip != 0; }

static void set_addr(uint32_t ip, uint32_t mask, uint32_t gw, uint8_t mode)
{
    if (ip != g_net.ip || mask != g_net.mask || gw != g_net.gw) s_addr_seq++;
    g_net.ip = ip; g_net.mask = mask; g_net.gw = gw; g_net.ip_mode = mode;
    if (!ip) { printf("NET: address released\r\n"); return; }
    printf("NET: address %s/%lu gw %s (%s)\r\n", Net_IpStr(ip), (unsigned long)(32 - __builtin_ctz(mask ? mask : 1)),
           Net_IpStr(gw), mode == NET_IP_DHCP ? "DHCP" : mode == NET_IP_LINKLOCAL ? "link-local" : "static");
}

static uint32_t s_conflicts, s_conflict_log_t;
uint32_t Net_Conflicts(void) { return s_conflicts; }

/* ------------------------------------------------------------------ ARP */
#define ARP_N 8
static struct { uint32_t ip; uint8_t mac[6]; uint32_t t; } s_arp[ARP_N];
static uint32_t s_arp_next, s_arp_req_ip, s_arp_req_t;

static void arp_learn(uint32_t ip, const uint8_t *mac)
{
    if (!ip || ip == 0xFFFFFFFFu || (ip >> 28) == 0xE || (mac[0] & 1)) return;
    for (int i = 0; i < ARP_N; i++)
        if (s_arp[i].ip == ip) { memcpy(s_arp[i].mac, mac, 6); s_arp[i].t = Sys_Ms(); return; }
    int i = (int)(s_arp_next++ % ARP_N);
    s_arp[i].ip = ip;
    memcpy(s_arp[i].mac, mac, 6);
    s_arp[i].t = Sys_Ms();
}

static void arp_send(uint16_t op, const uint8_t *tha, uint32_t tpa, uint32_t spa)
{
    uint8_t *f = Eth_TxBuf();
    if (!f) return;
    static const uint8_t bc[6] = { 255, 255, 255, 255, 255, 255 }, zero[6] = { 0 };
    memcpy(f, op == 2 ? tha : bc, 6);
    memcpy(f + 6, g_net.mac, 6);
    wr16(f + 12, 0x0806);
    wr16(f + 14, 1); wr16(f + 16, 0x0800); f[18] = 6; f[19] = 4; wr16(f + 20, op);
    memcpy(f + 22, g_net.mac, 6); wr32(f + 28, spa);
    memcpy(f + 32, op == 2 ? tha : zero, 6); wr32(f + 38, tpa);
    memset(f + 42, 0, 18);
    Eth_TxSend(60, 0);
}

/* link-local probing state (conflict detection reads ARP frames) */
static uint32_t s_ll_candidate, s_ll_conflict;

static void arp_rx(const uint8_t *f, uint32_t len)
{
    if (len < 42 || rd16(f + 14) != 1 || rd16(f + 16) != 0x0800) return;
    uint16_t op = rd16(f + 20);
    uint32_t spa = rd32(f + 28), tpa = rd32(f + 38);
    if (s_ll_candidate && (spa == s_ll_candidate || (op == 1 && spa == 0 && tpa == s_ll_candidate &&
                                                       memcmp(f + 22, g_net.mac, 6) != 0)))
        s_ll_conflict = 1;
    if (g_net.ip && spa == g_net.ip && memcmp(f + 22, g_net.mac, 6) != 0)   /* someone else uses our address */
    {
        s_conflicts++;
        if (Sys_Due(Sys_Ms(), s_conflict_log_t))
        {
            s_conflict_log_t = Sys_Ms() + 10000u;
            printf("NET: address conflict: %s is also used by %02X:%02X:%02X:%02X:%02X:%02X\r\n", Net_IpStr(spa),
                   f[22], f[23], f[24], f[25], f[26], f[27]);
        }
        return;                                       /* do not learn our own address for that MAC */
    }
    if (spa) arp_learn(spa, f + 22);
    if (op == 1 && g_net.ip && tpa == g_net.ip) arp_send(2, f + 22, spa, g_net.ip);
}

static const uint8_t *arp_lookup(uint32_t ip)
{
    for (int i = 0; i < ARP_N; i++) if (s_arp[i].ip == ip) return s_arp[i].mac;
    uint32_t now = Sys_Ms();
    if (ip != s_arp_req_ip || Sys_Due(now, s_arp_req_t))    /* at most one request per 200 ms */
    {
        s_arp_req_ip = ip;
        s_arp_req_t = now + 200;
        arp_send(1, 0, ip, g_net.ip);
    }
    return 0;
}

/* ------------------------------------------------------------------ IPv4 TX */
static uint16_t s_ip_id;

/* Ethernet + IPv4 header for dst; returns the frame (L4 at f + 14 + ihl) or 0 */
static uint8_t *ip_begin(uint32_t dst, const uint8_t *dst_mac_hint)
{
    uint8_t mac[6];
    if ((dst >> 28) == 0xE) { mac[0] = 1; mac[1] = 0; mac[2] = 0x5E; mac[3] = (uint8_t)(dst >> 16 & 0x7F); mac[4] = (uint8_t)(dst >> 8); mac[5] = (uint8_t)dst; }
    else if (dst == 0xFFFFFFFFu || (g_net.mask && (dst | g_net.mask) == 0xFFFFFFFFu)) memset(mac, 0xFF, 6);
    else if (dst_mac_hint) memcpy(mac, dst_mac_hint, 6);
    else
    {
        uint32_t hop = (g_net.gw && ((dst ^ g_net.ip) & g_net.mask)) ? g_net.gw : dst;
        const uint8_t *m = arp_lookup(hop);
        if (!m) return 0;
        memcpy(mac, m, 6);
    }
    uint8_t *f = Eth_TxBuf();
    if (!f) return 0;
    memcpy(f, mac, 6);
    memcpy(f + 6, g_net.mac, 6);
    wr16(f + 12, 0x0800);
    return f;
}

static void ip_finish(uint8_t *f, uint32_t src, uint32_t dst, uint8_t proto, uint8_t ttl, uint32_t l4len,
                      int router_alert, uint32_t tag, uint8_t dscp)
{
    uint8_t *ip = f + 14;
    uint32_t ihl = router_alert ? 24 : 20;
    ip[0] = (uint8_t)(0x40 | ihl / 4);
    ip[1] = (uint8_t)(dscp << 2);
    wr16(ip + 2, (uint16_t)(ihl + l4len));
    wr16(ip + 4, s_ip_id++);
    wr16(ip + 6, 0x4000);                 /* DF */
    ip[8] = ttl;
    ip[9] = proto;
    wr16(ip + 10, 0);
    wr32(ip + 12, src);
    wr32(ip + 16, dst);
    if (router_alert) { ip[20] = 0x94; ip[21] = 4; ip[22] = 0; ip[23] = 0; }
    wr16(ip + 10, csum_fold(csum_add(0, ip, ihl)));
    Eth_TxSend((uint16_t)(14 + ihl + l4len), tag);
}

/* ------------------------------------------------------------------ UDP */
#define UDP_N 12
static struct { uint16_t port; udp_handler_t h; } s_udp[UDP_N];
static uint8_t *s_udp_f;
static uint32_t s_udp_dst, s_udp_src_ip;
static uint16_t s_udp_dport, s_udp_sport;
static uint8_t s_udp_ttl, s_next_ttl, s_udp_dscp, s_next_dscp;

void Net_UdpBind(uint16_t port, udp_handler_t h)
{
    for (int i = 0; i < UDP_N; i++) if (!s_udp[i].port || s_udp[i].port == port) { s_udp[i].port = port; s_udp[i].h = h; return; }
}

void Net_UdpSetTtl(uint8_t ttl) { s_next_ttl = ttl; }
void Net_UdpSetDscp(uint8_t dscp) { s_next_dscp = dscp; }

static uint8_t *udp_begin_src(uint32_t dst, uint16_t dport, uint16_t sport, uint32_t src)
{
    uint8_t ttl = s_next_ttl ? s_next_ttl : ((dst >> 28) == 0xE ? 1 : 64);
    uint8_t dscp = s_next_dscp;
    s_next_ttl = 0;
    s_next_dscp = 0;
    s_udp_f = ip_begin(dst, 0);
    if (!s_udp_f) return 0;
    s_udp_dst = dst; s_udp_dport = dport; s_udp_sport = sport; s_udp_ttl = ttl; s_udp_src_ip = src; s_udp_dscp = dscp;
    return s_udp_f + 42;
}

uint8_t *Net_UdpBegin(uint32_t dst, uint16_t dport, uint16_t sport)
{
    return udp_begin_src(dst, dport, sport, g_net.ip);
}

void Net_UdpSend(uint32_t len, uint32_t tag)
{
    uint8_t *f = s_udp_f;
    if (!f) return;
    s_udp_f = 0;
    uint8_t *u = f + 34;
    wr16(u, s_udp_sport);
    wr16(u + 2, s_udp_dport);
    wr16(u + 4, (uint16_t)(8 + len));
    wr16(u + 6, 0);                      /* no checksum (allowed for IPv4) */
    ip_finish(f, s_udp_src_ip, s_udp_dst, 17, s_udp_ttl, 8 + len, 0, tag, s_udp_dscp);
}

/* ------------------------------------------------------------------ IGMPv2 */
#define GRP_N 8
static struct { uint32_t g; uint32_t t_report; uint8_t reports; } s_grp[GRP_N];

static void igmp_send(uint8_t type, uint32_t group)
{
    uint32_t dst = type == 0x17 ? IP4(224, 0, 0, 2) : group;
    uint8_t *f = ip_begin(dst, 0);
    if (!f) return;
    uint8_t *m = f + 14 + 24;
    m[0] = type; m[1] = 0; wr16(m + 2, 0); wr32(m + 4, group);
    if (g_net_diag) printf("NET: %lu ms IGMP %s %s\r\n", (unsigned long)Sys_Ms(), type == 0x17 ? "leave" : "report", Net_IpStr(group));
    wr16(m + 2, csum_fold(csum_add(0, m, 8)));
    ip_finish(f, g_net.ip, dst, 2, 1, 8, 1, 0, 0);
}

void Net_Join(uint32_t g)
{
    int fr = -1;
    for (int i = 0; i < GRP_N; i++) { if (s_grp[i].g == g) return; if (!s_grp[i].g && fr < 0) fr = i; }
    if (fr < 0) return;
    s_grp[fr].g = g;
    s_grp[fr].reports = 2;               /* two unsolicited reports, 1 s apart */
    s_grp[fr].t_report = Sys_Ms();
}

void Net_Leave(uint32_t g)
{
    for (int i = 0; i < GRP_N; i++)
        if (s_grp[i].g == g) { s_grp[i].g = 0; if (Net_Ready()) igmp_send(0x17, g); }
}

static int grp_joined(uint32_t g)
{
    if ((g & 0xFFFFFF00u) == IP4(224, 0, 0, 0)) return 1;     /* local control block */
    for (int i = 0; i < GRP_N; i++) if (s_grp[i].g == g) return 1;
    return 0;
}

static void igmp_rx(const uint8_t *m, uint32_t len)
{
    if (len < 8 || m[0] != 0x11) return;                       /* membership query (v1/v2/v3) */
    uint32_t grp = rd32(m + 4);
    if (g_net_diag) printf("NET: %lu ms IGMP query v%c group %s max %u\r\n", (unsigned long)Sys_Ms(), len > 8 ? '3' : '2', Net_IpStr(grp), m[1]);
    uint32_t maxms = m[1] ? m[1] * 100u : 1000u;
    if (len > 8 && m[1] >= 128) maxms = 1000;                  /* v3 float code: keep it simple */
    for (int i = 0; i < GRP_N; i++)
        if (s_grp[i].g && (!grp || grp == s_grp[i].g))
        {
            s_grp[i].reports = 1;
            s_grp[i].t_report = Sys_Ms() + rnd() % maxms;
        }
}

static void igmp_poll(uint32_t now)
{
    for (int i = 0; i < GRP_N; i++)
        if (s_grp[i].g && s_grp[i].reports && Sys_Due(now, s_grp[i].t_report))
        {
            igmp_send(0x16, s_grp[i].g);
            s_grp[i].reports--;
            s_grp[i].t_report = now + 1000;
        }
}

static void igmp_rejoin_all(void)
{
    for (int i = 0; i < GRP_N; i++) if (s_grp[i].g) { s_grp[i].reports = 2; s_grp[i].t_report = Sys_Ms(); }
}

/* ------------------------------------------------------------------ ICMP */
static void icmp_rx(const uint8_t *rxf, const uint8_t *ip, const uint8_t *m, uint32_t len)
{
    if (len < 8 || m[0] != 8 || rd32(ip + 16) != g_net.ip || len > 1400) return;     /* echo request */
    uint8_t *f = ip_begin(rd32(ip + 12), rxf + 6);
    if (!f) return;
    uint8_t *o = f + 34;
    memcpy(o, m, len);
    o[0] = 0;
    wr16(o + 2, 0);
    wr16(o + 2, csum_fold(csum_add(0, o, len)));
    ip_finish(f, g_net.ip, rd32(ip + 12), 1, 64, len, 0, 0, 0);
}

/* ------------------------------------------------------------------ TCP */
#define TCP_N 4
#define TCP_LISTEN_N 3
enum { TCP_FREE = 0, TCP_SYNRCVD, TCP_EST, TCP_LASTACK, TCP_FINWAIT, TCP_ARP, TCP_SYNSENT };
struct tcp_conn
{
    uint8_t  state, retries;
    uint8_t  client;                     /* opened by Net_TcpConnect */
    uint16_t gen;                        /* client handle generation */
    const uint8_t *pend;                 /* client: request to send once established */
    uint16_t pend_len;
    uint32_t t_open;
    uint8_t  mac[6];
    uint32_t rip;
    uint16_t rport, lport;
    uint32_t snd_una, snd_nxt, rcv_nxt;
    uint32_t t_rtx, t_idle;
    uint16_t seg_len;                    /* unacked segment (for retransmission) */
    uint8_t  seg_flags;
    uint8_t  seg[1400];
    uint16_t req_len;
    uint8_t  req[TCP_REQ_MAX];
    tcp_handler_t h;
};
static tcp_conn_t s_tcp[TCP_N];
static struct { uint16_t port; tcp_handler_t h; } s_tcpl[TCP_LISTEN_N];

void Net_TcpListen(uint16_t port, tcp_handler_t h)
{
    for (int i = 0; i < TCP_LISTEN_N; i++) if (!s_tcpl[i].port || s_tcpl[i].port == port) { s_tcpl[i].port = port; s_tcpl[i].h = h; return; }
}

#define TF_FIN 0x01
#define TF_SYN 0x02
#define TF_RST 0x04
#define TF_PSH 0x08
#define TF_ACK 0x10

static void tcp_raw(const uint8_t *mac, uint32_t rip, uint16_t lport, uint16_t rport, uint32_t seq, uint32_t ack,
                    uint8_t flags, uint16_t win, const uint8_t *data, uint32_t len)
{
    uint8_t *f = ip_begin(rip, mac);
    if (!f) return;
    uint8_t *t = f + 34;
    uint32_t hl = (flags & TF_SYN) ? 24 : 20;
    wr16(t, lport); wr16(t + 2, rport); wr32(t + 4, seq); wr32(t + 8, ack);
    t[12] = (uint8_t)(hl / 4 << 4); t[13] = flags; wr16(t + 14, win); wr16(t + 16, 0); wr16(t + 18, 0);
    if (hl == 24) { t[20] = 2; t[21] = 4; wr16(t + 22, 1400); }        /* MSS */
    if (len) memcpy(t + hl, data, len);
    uint8_t ph[12];
    wr32(ph, g_net.ip); wr32(ph + 4, rip); ph[8] = 0; ph[9] = 6; wr16(ph + 10, (uint16_t)(hl + len));
    wr16(t + 16, csum_fold(csum_add(csum_add(0, ph, 12), t, hl + len)));
    ip_finish(f, g_net.ip, rip, 6, 64, hl + len, 0, 0, 0);
}

static uint16_t tcp_win(tcp_conn_t *c) { return (uint16_t)(TCP_REQ_MAX - c->req_len); }

static void tcp_out(tcp_conn_t *c, uint8_t flags, const uint8_t *data, uint32_t len)
{
    tcp_raw(c->mac, c->rip, c->lport, c->rport, c->snd_nxt, c->rcv_nxt, flags, tcp_win(c), data, len);
    if (len || (flags & (TF_SYN | TF_FIN)))
    {
        if (len) memcpy(c->seg, data, len);
        c->seg_len = (uint16_t)len;
        c->seg_flags = flags;
        c->snd_nxt += len + ((flags & (TF_SYN | TF_FIN)) ? 1u : 0u);
        c->t_rtx = Sys_Ms() + 300;
        c->retries = 0;
    }
}

int Net_TcpSend(tcp_conn_t *c, const void *data, uint32_t len)
{
    if (c->state != TCP_EST || c->snd_una != c->snd_nxt || len > sizeof(c->seg)) return -1;
    tcp_out(c, TF_ACK | TF_PSH, (const uint8_t *)data, len);
    return 0;
}

/* reply and close in one segment (HTTP with Connection: close) */
int Net_TcpSendClose(tcp_conn_t *c, const void *data, uint32_t len)
{
    if (c->state != TCP_EST || c->snd_una != c->snd_nxt || len > sizeof(c->seg)) return -1;
    tcp_out(c, TF_ACK | TF_PSH | TF_FIN, (const uint8_t *)data, len);
    c->state = TCP_FINWAIT;
    return 0;
}

void Net_TcpClose(tcp_conn_t *c)
{
    if (c->state == TCP_EST) { tcp_out(c, TF_ACK | TF_FIN, 0, 0); c->state = TCP_FINWAIT; }
}

/* ---- client ---- */
static uint16_t s_tcp_gen, s_eph;

int Net_TcpConnect(uint32_t ip, uint16_t port, tcp_handler_t h, const void *req, uint32_t len)
{
    if (!Net_Ready() || !ip || len > sizeof(s_tcp[0].seg)) return -1;
    int k = -1;
    for (int i = 0; i < TCP_N && k < 0; i++) if (!s_tcp[i].state) k = i;
    if (k < 0) return -1;                       /* clients never take a busy slot */
    tcp_conn_t *c = &s_tcp[k];
    memset(c, 0, sizeof(*c));
    if (!s_eph) s_eph = (uint16_t)(49152u + rnd() % 8192u);
    c->lport = s_eph;
    s_eph = (uint16_t)(s_eph >= 65535u ? 49152u : s_eph + 1u);
    c->rip = ip; c->rport = port; c->h = h;
    c->client = 1;
    c->gen = (uint16_t)(++s_tcp_gen & 0x7FFF);
    c->pend = (const uint8_t *)req; c->pend_len = (uint16_t)len;
    c->snd_una = c->snd_nxt = rnd() << 8;
    c->t_idle = c->t_open = Sys_Ms();
    c->state = TCP_ARP;                         /* tcp_poll: resolve the next hop, then SYN */
    return (int)c->gen << 4 | k;
}

static tcp_conn_t *tcp_by_handle(int h)
{
    if (h < 0 || (h & 15) >= TCP_N) return 0;
    tcp_conn_t *c = &s_tcp[h & 15];
    return (c->state && c->client && c->gen == (uint16_t)(h >> 4)) ? c : 0;
}
int Net_TcpAlive(int h) { return tcp_by_handle(h) != 0; }
int Net_TcpHandleOf(tcp_conn_t *c) { return c->client ? (int)c->gen << 4 | (int)(c - s_tcp) : -1; }

void Net_TcpAbort(int h)
{
    tcp_conn_t *c = tcp_by_handle(h);
    if (!c) return;
    if (c->state != TCP_ARP) tcp_raw(c->mac, c->rip, c->lport, c->rport, c->snd_nxt, c->rcv_nxt, TF_RST | TF_ACK, 0, 0, 0);
    c->state = TCP_FREE;
}

static void tcp_rx(const uint8_t *rxf, const uint8_t *ip, const uint8_t *t, uint32_t len)
{
    if (len < 20) return;
    uint32_t hl = (uint32_t)(t[12] >> 4) * 4u;
    if (hl < 20 || hl > len) return;
    uint32_t rip = rd32(ip + 12);
    uint16_t rport = rd16(t), lport = rd16(t + 2);
    uint32_t seq = rd32(t + 4), ack = rd32(t + 8);
    uint8_t fl = t[13];
    const uint8_t *data = t + hl;
    uint32_t dlen = len - hl;
    tcp_conn_t *c = 0;
    for (int i = 0; i < TCP_N; i++)
        if (s_tcp[i].state && s_tcp[i].rip == rip && s_tcp[i].rport == rport && s_tcp[i].lport == lport) c = &s_tcp[i];
    if (!c)
    {
        if (fl & TF_RST) return;
        tcp_handler_t h = 0;
        for (int i = 0; i < TCP_LISTEN_N; i++) if (s_tcpl[i].port == lport) h = s_tcpl[i].h;
        if (!h || (fl & (TF_SYN | TF_ACK)) != TF_SYN)
        {
            if (fl & TF_ACK) tcp_raw(rxf + 6, rip, lport, rport, ack, 0, TF_RST, 0, 0, 0);
            else tcp_raw(rxf + 6, rip, lport, rport, 0, seq + dlen + ((fl & TF_SYN) ? 1u : 0u), TF_RST | TF_ACK, 0, 0, 0);
            return;
        }
        for (int i = 0; i < TCP_N && !c; i++) if (!s_tcp[i].state) c = &s_tcp[i];
        if (!c)                                   /* all busy: drop the oldest */
        {
            c = &s_tcp[0];
            for (int i = 1; i < TCP_N; i++) if ((int32_t)(s_tcp[i].t_idle - c->t_idle) < 0) c = &s_tcp[i];
        }
        memset(c, 0, sizeof(*c));
        memcpy(c->mac, rxf + 6, 6);
        c->rip = rip; c->rport = rport; c->lport = lport; c->h = h;
        c->rcv_nxt = seq + 1;
        c->snd_una = c->snd_nxt = rnd() << 8;
        c->state = TCP_SYNRCVD;
        c->t_idle = Sys_Ms();
        tcp_out(c, TF_SYN | TF_ACK, 0, 0);
        return;
    }
    c->t_idle = Sys_Ms();
    if (c->state == TCP_ARP) return;
    if (c->state == TCP_SYNSENT)                /* client: waiting for SYN+ACK */
    {
        if ((fl & TF_ACK) && ack != c->snd_nxt) return;
        if (fl & TF_RST) { if (fl & TF_ACK) c->state = TCP_FREE; return; }   /* refused */
        if ((fl & (TF_SYN | TF_ACK)) != (TF_SYN | TF_ACK)) return;
        c->snd_una = ack;
        c->rcv_nxt = seq + 1;
        c->seg_len = 0; c->seg_flags = 0;
        c->state = TCP_EST;
        if (c->pend_len) tcp_out(c, TF_ACK | TF_PSH, c->pend, c->pend_len);
        else tcp_raw(c->mac, rip, lport, rport, c->snd_nxt, c->rcv_nxt, TF_ACK, tcp_win(c), 0, 0);
        c->pend_len = 0;
        return;
    }
    if (fl & TF_RST) { c->state = TCP_FREE; return; }
    if (fl & TF_SYN) { tcp_raw(c->mac, rip, lport, rport, c->snd_nxt - 1, c->rcv_nxt, TF_SYN | TF_ACK, tcp_win(c), 0, 0); return; }
    if (fl & TF_ACK)
    {
        if ((int32_t)(ack - c->snd_una) > 0 && (int32_t)(ack - c->snd_nxt) <= 0) c->snd_una = ack;
        if (c->snd_una == c->snd_nxt) c->seg_len = 0, c->seg_flags = 0;
        if (c->state == TCP_SYNRCVD && c->snd_una == c->snd_nxt) c->state = TCP_EST;
        if (c->state == TCP_LASTACK && c->snd_una == c->snd_nxt) { c->state = TCP_FREE; return; }
    }
    int need_ack = 0;
    if (dlen)
    {
        if (seq == c->rcv_nxt && c->state == TCP_EST)
        {
            uint32_t n = dlen;
            if (n > (uint32_t)(TCP_REQ_MAX - c->req_len)) n = TCP_REQ_MAX - c->req_len;
            memcpy(c->req + c->req_len, data, n);
            c->req_len = (uint16_t)(c->req_len + n);
            c->rcv_nxt += n;
            uint32_t una = c->snd_nxt;
            uint32_t used = c->h(c, c->req, c->req_len);
            if (used > c->req_len) used = c->req_len;
            memmove(c->req, c->req + used, c->req_len - used);
            c->req_len = (uint16_t)(c->req_len - used);
            if (c->snd_nxt == una) need_ack = 1;   /* handler sent nothing: pure ACK */
        }
        else need_ack = 1;
    }
    if ((fl & TF_FIN) && seq + dlen == c->rcv_nxt)
    {
        c->rcv_nxt++;
        if (c->state == TCP_FINWAIT) { tcp_raw(c->mac, rip, lport, rport, c->snd_nxt, c->rcv_nxt, TF_ACK, 0, 0, 0); c->state = TCP_FREE; return; }
        c->state = TCP_LASTACK;
        tcp_out(c, TF_FIN | TF_ACK, 0, 0);
        return;
    }
    if (need_ack && c->state) tcp_raw(c->mac, rip, lport, rport, c->snd_nxt, c->rcv_nxt, TF_ACK, tcp_win(c), 0, 0);
}

static void tcp_poll(uint32_t now)
{
    for (int i = 0; i < TCP_N; i++)
    {
        tcp_conn_t *c = &s_tcp[i];
        if (!c->state) continue;
        if (c->state == TCP_ARP)                    /* client: next hop's MAC, then SYN */
        {
            uint32_t hop = (g_net.gw && ((c->rip ^ g_net.ip) & g_net.mask)) ? g_net.gw : c->rip;
            const uint8_t *m = arp_lookup(hop);
            if (m)
            {
                memcpy(c->mac, m, 6);
                c->state = TCP_SYNSENT;
                tcp_out(c, TF_SYN, 0, 0);
            }
            else if (Sys_Due(now, c->t_open + 3000u)) c->state = TCP_FREE;
            continue;
        }
        /* our FIN was acknowledged but the peer keeps its side open: free the slot after 2 s */
        if (c->state == TCP_FINWAIT && c->snd_una == c->snd_nxt && Sys_Due(now, c->t_idle + 2000u)) { c->state = TCP_FREE; continue; }
        if (Sys_Due(now, c->t_idle + 60000u)) { tcp_raw(c->mac, c->rip, c->lport, c->rport, c->snd_nxt, c->rcv_nxt, TF_RST | TF_ACK, 0, 0, 0); c->state = 0; continue; }
        if (c->snd_una != c->snd_nxt && Sys_Due(now, c->t_rtx))
        {
            if (++c->retries > 6) { c->state = 0; continue; }
            uint32_t sn = c->snd_una;
            tcp_raw(c->mac, c->rip, c->lport, c->rport, sn, c->rcv_nxt, c->seg_flags, tcp_win(c), c->seg, c->seg_len);
            c->t_rtx = now + (300u << (c->retries < 4 ? c->retries : 4));
        }
    }
}

/* hardware TX timestamps (eth.c) belong to the PTP code */
void Net_TxTimestamp(uint32_t tag, const eth_ts_t *ts) { Ptp_TxTimestamp(tag, ts); }

/* ------------------------------------------------------------------ RX dispatch */
static uint32_t s_rx_ip, s_rx_udp_unbound;

void Net_Rx(uint8_t *f, uint32_t len, const eth_ts_t *ts)
{
    if (len < 14) return;
    uint16_t et = rd16(f + 12);
    if (et == 0x0806) { arp_rx(f, len); return; }
    if (et != 0x0800 || len < 34) return;
    const uint8_t *ip = f + 14;
    uint32_t ihl = (uint32_t)(ip[0] & 15) * 4u, tot = rd16(ip + 2);
    if ((ip[0] >> 4) != 4 || ihl < 20 || tot < ihl || 14 + tot > len) return;
    if (rd16(ip + 6) & 0x3FFF) return;                      /* fragments: not supported */
    uint32_t src = rd32(ip + 12), dst = rd32(ip + 16);
    int mc = (dst >> 28) == 0xE;
    int ours = dst == g_net.ip || dst == 0xFFFFFFFFu || (g_net.mask && (dst | g_net.mask) == 0xFFFFFFFFu) ||
               (mc && grp_joined(dst)) || (!g_net.ip && ip[9] == 17);
    if (!ours) return;
    s_rx_ip++;
    if (src && g_net.ip && !((src ^ g_net.ip) & g_net.mask)) arp_learn(src, f + 6);
    const uint8_t *l4 = ip + ihl;
    uint32_t l4len = tot - ihl;
    switch (ip[9])
    {
    case 1: icmp_rx(f, ip, l4, l4len); break;
    case 2: igmp_rx(l4, l4len); break;
    case 6: if (dst == g_net.ip) tcp_rx(f, ip, l4, l4len); break;
    case 17:
    {
        if (l4len < 8) return;
        uint32_t ul = rd16(l4 + 4);
        if (ul < 8 || ul > l4len) return;
        udp_info_t u = { f + 6, src, dst, rd16(l4), rd16(l4 + 2), ts };
        for (int i = 0; i < UDP_N; i++)
            if (s_udp[i].port == u.dst_port) { s_udp[i].h(&u, l4 + 8, ul - 8); return; }
        s_rx_udp_unbound++;
        break;
    }
    default: break;
    }
}

/* ------------------------------------------------------------------ DHCP + link-local + static */
enum { AD_IDLE, AD_DISCOVER, AD_REQUEST, AD_BOUND, AD_LL_PROBE, AD_LL_ANNOUNCE, AD_START, AD_STATIC };
static uint8_t s_ad, s_ad_tries, s_ll_n;
static uint8_t s_cfg_known;                     /* Net_SetAddrConfig called (or 3 s since boot passed) */
static uint32_t s_st_ip, s_st_mask, s_st_gw;    /* static address, s_st_ip 0 = automatic */
static uint32_t s_ad_t, s_xid, s_offer_ip, s_server, s_lease, s_bound_t, s_dhcp_retry_t;
static uint32_t s_offer_mask, s_offer_gw;

static void dhcp_send(uint8_t type)
{
    uint8_t *p = udp_begin_src(0xFFFFFFFFu, 67, 68, 0);
    if (!p) return;
    memset(p, 0, 240);
    p[0] = 1; p[1] = 1; p[2] = 6;
    wr32(p + 4, s_xid);
    wr16(p + 10, 0x8000);                       /* broadcast replies (no address yet) */
    memcpy(p + 28, g_net.mac, 6);
    wr32(p + 236, 0x63825363u);
    uint8_t *o = p + 240;
    *o++ = 53; *o++ = 1; *o++ = type;
    *o++ = 61; *o++ = 7; *o++ = 1; memcpy(o, g_net.mac, 6); o += 6;
    uint32_t hl = (uint32_t)strlen(g_net.host);
    *o++ = 12; *o++ = (uint8_t)hl; memcpy(o, g_net.host, hl); o += hl;
    if (type == 3) { *o++ = 50; *o++ = 4; wr32(o, s_offer_ip); o += 4; *o++ = 54; *o++ = 4; wr32(o, s_server); o += 4; }
    *o++ = 55; *o++ = 3; *o++ = 1; *o++ = 3; *o++ = 51;
    *o++ = 255;
    while ((uint32_t)(o - p) < 300) *o++ = 0;
    Net_UdpSend((uint32_t)(o - p), 0);
}

static void dhcp_rx(const udp_info_t *u, const uint8_t *p, uint32_t len)
{
    (void)u;
    if (len < 240 || p[0] != 2 || rd32(p + 4) != s_xid || rd32(p + 236) != 0x63825363u) return;
    if (memcmp(p + 28, g_net.mac, 6)) return;
    uint8_t type = 0;
    uint32_t mask = 0, gw = 0, srv = 0, lease = 3600;
    for (uint32_t i = 240; i + 1 < len && p[i] != 255; )
    {
        if (p[i] == 0) { i++; continue; }
        uint8_t c = p[i], l = p[i + 1];
        const uint8_t *v = p + i + 2;
        if (i + 2 + l > len) break;
        if (c == 53 && l >= 1) type = v[0];
        else if (c == 1 && l >= 4) mask = rd32(v);
        else if (c == 3 && l >= 4) gw = rd32(v);
        else if (c == 54 && l >= 4) srv = rd32(v);
        else if (c == 51 && l >= 4) lease = rd32(v);
        i += 2u + l;
    }
    uint32_t yi = rd32(p + 16);
    if (type == 2 && s_ad == AD_DISCOVER)                  /* OFFER */
    {
        s_offer_ip = yi; s_server = srv; s_offer_mask = mask; s_offer_gw = gw;
        s_ad = AD_REQUEST; s_ad_tries = 0; s_ad_t = Sys_Ms();
    }
    else if (type == 5 && (s_ad == AD_REQUEST || s_ad == AD_BOUND))   /* ACK */
    {
        if (!mask) mask = IP4(255, 255, 255, 0);
        s_lease = lease < 60 ? 60 : lease;
        s_bound_t = Sys_Ms();
        s_ad = AD_BOUND;
        s_ll_candidate = 0;
        if (yi != g_net.ip || g_net.ip_mode != NET_IP_DHCP) { set_addr(yi, mask, gw, NET_IP_DHCP); igmp_rejoin_all(); }
    }
    else if (type == 6) { s_ad = AD_DISCOVER; s_ad_tries = 0; s_ad_t = Sys_Ms() + 1000; }   /* NAK */
}

static void ll_next_candidate(void)
{
    uint32_t h = (uint32_t)g_net.mac[3] << 16 | (uint32_t)g_net.mac[4] << 8 | g_net.mac[5];
    h = h * 2654435761u + s_ll_n++ * 40503u;
    uint32_t x = 1 + (h >> 8) % 254, y = 1 + h % 254;
    s_ll_candidate = IP4(169, 254, x, y);
    s_ll_conflict = 0;
    s_ad = AD_LL_PROBE; s_ad_tries = 0; s_ad_t = Sys_Ms() + rnd() % 200;
}

static void static_start(uint32_t now)
{
    s_ll_candidate = 0;
    set_addr(s_st_ip, s_st_mask, s_st_gw, NET_IP_STATIC);
    igmp_rejoin_all();
    s_ad = AD_STATIC; s_ad_tries = 0; s_ad_t = now;   /* then two gratuitous ARPs, 1 s apart */
}

static void auto_start(uint32_t now)
{
    if (g_net.ip_mode == NET_IP_STATIC) set_addr(0, 0, 0, NET_IP_NONE);
    s_ll_candidate = 0;
    s_xid = rnd() ^ ((uint32_t)g_net.mac[5] << 24);
    s_ad = AD_DISCOVER; s_ad_tries = 0; s_ad_t = now;
}

static int mask_ok(uint32_t m) { uint32_t h = ~m; return m && (h & (h + 1u)) == 0; }   /* contiguous */

void Net_SetAddrConfig(uint32_t ip, uint32_t mask, uint32_t gw)
{
    if (ip)
    {
        uint32_t h = ip & ~mask;
        uint8_t a = (uint8_t)(ip >> 24);
        if (!mask_ok(mask) || __builtin_popcount(mask) < 8 || __builtin_popcount(mask) > 30 ||
            a == 0 || a == 127 || a >= 224 || h == 0 || h == ~mask)
        {
            printf("NET: static address %s/%s is not usable - using DHCP / link-local\r\n", Net_IpStr(ip), Net_IpStr(mask));
            ip = mask = gw = 0;
        }
        else if (gw && (((gw ^ ip) & mask) || gw == ip))
        {
            printf("NET: gateway %s is not in %s/%s - no gateway\r\n", Net_IpStr(gw), Net_IpStr(ip), Net_IpStr(mask));
            gw = 0;
        }
    }
    else mask = gw = 0;
    int changed = !s_cfg_known || ip != s_st_ip || mask != s_st_mask || gw != s_st_gw;
    int was_known = s_cfg_known;
    s_cfg_known = 1;
    s_st_ip = ip; s_st_mask = mask; s_st_gw = gw;
    if (!changed) return;
    printf("NET: address mode %s\r\n", ip ? "static" : "automatic (DHCP / link-local)");
    if (!Eth_LinkUp() || s_ad == AD_START) return;  /* applied at link up / by AD_START */
    if (!was_known && !ip) return;                  /* boot timeout already started DHCP */
    uint32_t now = Sys_Ms();
    if (ip) static_start(now);
    else if (g_net.ip_mode == NET_IP_STATIC || !g_net.ip) auto_start(now);
}

static void addr_poll(uint32_t now)
{
    static int last_link;
    int link = Eth_LinkUp() != 0;
    if (link != last_link)
    {
        last_link = link;
        if (link)
        {
            printf("NET: link up %d Mbit/s\r\n", Eth_LinkUp());
            s_ad = AD_START; s_ad_t = now + 200;
            igmp_rejoin_all();
        }
        else printf("NET: link down\r\n");
    }
    if (!link) return;
    switch (s_ad)
    {
    case AD_START:                                 /* wait for the address settings (V3F) */
        if (!Sys_Due(now, s_ad_t)) break;
        if (!s_cfg_known)
        {
            if (now < 3000u) break;
            s_cfg_known = 1;
            printf("NET: no address settings from the V3F - DHCP / link-local\r\n");
        }
        if (s_st_ip) static_start(now); else auto_start(now);
        break;
    case AD_STATIC:
        if (s_ad_tries >= 2 || !Sys_Due(now, s_ad_t)) break;
        arp_send(1, 0, g_net.ip, g_net.ip);        /* gratuitous ARP: neighbours update their caches */
        s_ad_t = now + 1000;
        s_ad_tries++;
        break;
    case AD_DISCOVER:
        if (!Sys_Due(now, s_ad_t)) break;
        if (s_ad_tries >= 3 && g_net.ip_mode != NET_IP_LINKLOCAL && !s_ll_candidate) { ll_next_candidate(); break; }
        if (s_ad_tries >= 3 && (g_net.ip_mode == NET_IP_LINKLOCAL))   /* keep the LL address, retry later */
        { s_ad = AD_IDLE; s_dhcp_retry_t = now + 30000; break; }
        dhcp_send(1);
        s_ad_t = now + (2000u << s_ad_tries);
        s_ad_tries++;
        break;
    case AD_REQUEST:
        if (!Sys_Due(now, s_ad_t)) break;
        if (s_ad_tries >= 3) { s_ad = AD_DISCOVER; s_ad_tries = 0; s_ad_t = now; break; }
        dhcp_send(3);
        s_ad_t = now + 2000;
        s_ad_tries++;
        break;
    case AD_BOUND:
        if (Sys_Due(now, s_bound_t + s_lease * 500u))            /* T1: renew */
        {
            s_offer_ip = g_net.ip;
            s_ad = AD_REQUEST; s_ad_tries = 0; s_ad_t = now;
            s_xid = rnd();
        }
        break;
    case AD_IDLE:
        if (g_net.ip_mode == NET_IP_LINKLOCAL && Sys_Due(now, s_dhcp_retry_t))
        { s_xid = rnd(); s_ad = AD_DISCOVER; s_ad_tries = 0; s_ad_t = now; }
        break;
    case AD_LL_PROBE:
        if (s_ll_conflict) { printf("NET: link-local %s in use\r\n", Net_IpStr(s_ll_candidate)); ll_next_candidate(); break; }
        if (!Sys_Due(now, s_ad_t)) break;
        if (s_ad_tries < 3) { arp_send(1, 0, s_ll_candidate, 0); s_ad_tries++; s_ad_t = now + 300; break; }
        set_addr(s_ll_candidate, IP4(255, 255, 0, 0), 0, NET_IP_LINKLOCAL);
        igmp_rejoin_all();
        s_ad = AD_LL_ANNOUNCE; s_ad_tries = 0; s_ad_t = now;
        break;
    case AD_LL_ANNOUNCE:
        if (!Sys_Due(now, s_ad_t)) break;
        arp_send(1, 0, g_net.ip, g_net.ip);
        s_ad_t = now + 1000;
        if (++s_ad_tries >= 2)
        {
            s_ll_candidate = 0;
            s_ad = AD_IDLE; s_dhcp_retry_t = now + 30000;
        }
        break;
    default: break;
    }
}

/* ------------------------------------------------------------------ init / poll */
void Net_Init(void)
{
    memset(&g_net, 0, sizeof(g_net));
    Eth_GetMac(g_net.mac);
    sprintf(g_net.host, "D-FACE-%02X%02X", g_net.mac[4], g_net.mac[5]);
    s_rand = (uint32_t)g_net.mac[5] << 16 | g_net.mac[4] << 8 | g_net.mac[3];
    Net_UdpBind(68, dhcp_rx);
    Eth_Init(g_net.mac);
    printf("NET: MAC %02X:%02X:%02X:%02X:%02X:%02X host %s\r\n", g_net.mac[0], g_net.mac[1], g_net.mac[2],
           g_net.mac[3], g_net.mac[4], g_net.mac[5], g_net.host);
}

void Net_Poll(void)
{
    Eth_Poll();
    uint32_t now = Sys_Ms();
    addr_poll(now);
    if (Net_Ready())
    {
        igmp_poll(now);
        tcp_poll(now);
    }
}

void Net_PrintStatus(void)
{
    static const char *const mode[] = { "none", "DHCP", "link-local", "static" };
    printf("NET %s %s/%s gw %s (%s, setting %s), rx ip %lu (udp unbound %lu), addr state %u, conflicts %lu\r\n",
           g_net.host, Net_IpStr(g_net.ip), Net_IpStr(g_net.mask), Net_IpStr(g_net.gw), mode[g_net.ip_mode & 3],
           !s_cfg_known ? "pending" : s_st_ip ? "static" : "auto", (unsigned long)s_rx_ip, (unsigned long)s_rx_udp_unbound,
           s_ad, (unsigned long)s_conflicts);
}
