#ifndef NET_H
#define NET_H
/*
 * net.h - minimal IPv4 stack for the AES67 functions on the V5F (polled, no OS):
 * ARP (reply + cache, learned from received frames), ICMP echo, IGMPv2 membership,
 * UDP send/receive with per-port handlers, DHCP client with IPv4 link-local fallback
 * (169.254/16, RFC 3927 style) or a static address, and a small TCP server (a few connections, one request
 * buffer each, enough for RTSP DESCRIBE).
 * IP addresses are host-order uint32_t.
 */
#include <stdint.h>
#include "eth.h"

#define IP4(a, b, c, d) (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

enum { NET_IP_NONE = 0, NET_IP_DHCP, NET_IP_LINKLOCAL, NET_IP_STATIC };

typedef struct
{
    uint8_t  mac[6];
    uint32_t ip, mask, gw;
    uint8_t  ip_mode;          /* NET_IP_* of the current address */
    char     host[24];         /* host name (mDNS, SDP) */
} net_cfg_t;
extern net_cfg_t g_net;
extern uint8_t g_net_diag;

void Net_Init(void);
void Net_Poll(void);                    /* Eth_Poll + address management + IGMP */
int  Net_Ready(void);                   /* link up and an address configured */
uint32_t Net_AddrSeq(void);             /* +1 whenever the address changes (re-announce streams) */
/* Address configuration (V3F settings through SHM, V5F main.c): ip 0 = automatic (DHCP with
 * 169.254/16 fallback), else a static ip / mask / gw (gw 0 = none). Takes effect at once, also
 * while the link is up. An invalid static address is logged and treated as automatic. Until the
 * first call (at most 3 s after boot) the stack waits before it starts DHCP. */
void Net_SetAddrConfig(uint32_t ip, uint32_t mask, uint32_t gw);
uint32_t Net_Conflicts(void);           /* ARP frames from another MAC claiming our address */

/* ---- UDP ---- */
typedef struct
{
    const uint8_t *src_mac;
    uint32_t src_ip, dst_ip;
    uint16_t src_port, dst_port;
    const eth_ts_t *ts;                 /* hardware RX timestamp */
} udp_info_t;
typedef void (*udp_handler_t)(const udp_info_t *u, const uint8_t *data, uint32_t len);

void Net_UdpBind(uint16_t port, udp_handler_t h);
/* Start a datagram: returns the payload pointer (or 0: no TX buffer / destination MAC not
 * known yet - an ARP request has been sent, try again later). Then fill the payload and call
 * Net_UdpSend. tag != 0: hardware TX timestamp -> Net_TxTimestamp -> the PTP code. */
uint8_t *Net_UdpBegin(uint32_t dst_ip, uint16_t dst_port, uint16_t src_port);
void     Net_UdpSend(uint32_t payload_len, uint32_t tag);
void     Net_UdpSetTtl(uint8_t ttl);    /* for the next Net_UdpBegin only */
void     Net_UdpSetDscp(uint8_t dscp);  /* for the next Net_UdpBegin only (46 = EF, 34 = AF41) */

/* ---- multicast ---- */
void Net_Join(uint32_t group);
void Net_Leave(uint32_t group);

/* ---- TCP server ---- */
#define TCP_REQ_MAX 2048
typedef struct tcp_conn tcp_conn_t;
/* called when new data arrived; req/len = everything received on the connection so far.
 * Return the number of bytes consumed (the rest stays for the next call). */
typedef uint32_t (*tcp_handler_t)(tcp_conn_t *c, const uint8_t *req, uint32_t len);
void Net_TcpListen(uint16_t port, tcp_handler_t h);
int  Net_TcpSend(tcp_conn_t *c, const void *data, uint32_t len);   /* one segment, <= 1400 B */
void Net_TcpClose(tcp_conn_t *c);
int  Net_TcpSendClose(tcp_conn_t *c, const void *data, uint32_t len);   /* reply + FIN */
/* TCP client: connect to ip:port and send req (<= 1400 B, must stay valid until sent) once the
 * connection is up; received data goes to h as for a server. Returns a handle (>= 0) or -1 (no
 * free connection / no address). The connection ends by Net_TcpClose (from h), the peer, a
 * timeout (3 s for ARP, SYN retries) or Net_TcpAbort. */
int  Net_TcpConnect(uint32_t ip, uint16_t port, tcp_handler_t h, const void *req, uint32_t len);
int  Net_TcpAlive(int handle);          /* the connection behind handle still exists */
int  Net_TcpHandleOf(tcp_conn_t *c);    /* handle of a client connection, -1 for server ones */
void Net_TcpAbort(int handle);          /* RST + free, if it still exists */

/* PTP TX timestamps are delivered here by eth.c (the tag is the PTP code's) */
void Ptp_TxTimestamp(uint32_t tag, const eth_ts_t *ts);

void Net_PrintStatus(void);
const char *Net_IpStr(uint32_t ip);     /* static buffer, 4 rotating */

#endif
