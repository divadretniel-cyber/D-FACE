/*
 * aes67.c - AES67 / RAVENNA streams (see aes67.h): RTP TX + RX, jitter buffer and playout
 * into the TDM link, SAP announce + listen, SDP, RTSP DESCRIBE server.
 */
#include <string.h>
#include <stdlib.h>
#include "debug.h"
#include "aes67.h"
#include "net.h"
#include "ptp.h"
#include "mclk.h"
#include "eth.h"
#include "nmos.h"
#include "usb_dev.h"
#include "tdm_link.h"
#include "systime.h"
#include "../../V3F/User/ipc_shared.h"

#define RTP_PORT     5004
#define RTP_PT       98
#define PKT_FRAMES   s_pkt_frames           /* frames per TX packet: 48 / 24 / 12 / 6 (Et<n>) */
#define JB_FRAMES    4096u                  /* jitter buffer: 85 ms at 48 kHz (24-bit packed, 96 KB) */
#define SAP_GROUP    IP4(239, 255, 255, 255)
#define SAP_PORT     9875
#define RTSP_PORT    554
#define NSESS        8
#define PO_LEAD      (SHM.sample_rate > 48000u ? 96u : 64u)   /* playout: frames ahead of the SAI DMA (1 ms / 1.33 ms) */

typedef struct
{
    uint8_t  used;
    uint32_t src_ip;                        /* SAP origin */
    uint16_t hash;
    char     name[32];
    uint32_t mcast;
    uint16_t port;
    uint8_t  pt, ch, bps;                   /* bytes per sample: 3 = L24, 2 = L16 */
    uint32_t rate;
    uint32_t ts_off;                        /* a=mediaclk:direct= */
    uint16_t ptime_us;
    uint32_t t_last;
} sess_t;

static uint8_t  s_active;

/* ---- TX ---- */
static char     s_tx_name[32];
static uint32_t s_tx_group, s_ssrc, s_tx_mseq;
static uint16_t s_seq;
static uint64_t s_tx_next;
static uint8_t  s_tx_on;
static uint32_t s_tx_pkts, s_tx_drop, s_tx_resync;
static char     s_sdp[720];
static uint32_t s_sdp_seq, s_sdp_ver, s_sdp_key_ip, s_sdp_key_gm, s_sdp_key_rate;
static uint32_t s_pkt_frames = 48, s_sdp_key_pkt;
static uint8_t  s_tx_ch = 8;             /* 8 at 100 Mbit/s, 2 (inputs 1/2) on a 10 Mbit/s link */
static uint16_t s_sap_hash;
static uint32_t s_t_sap;
static uint8_t  s_sap_n;

/* ---- sessions (SAP) ---- */
static sess_t   s_sess[NSESS];

/* ---- RX ---- */
static sess_t   s_rxs;
static uint8_t  s_rx_on;
static char     s_rx_want[32];             /* "" = auto, "-" = off, else session name */
static uint8_t  s_jb[JB_FRAMES][TDM_SLOTS * 3];   /* 24-bit samples, big endian (as in L24) */
static uint8_t  s_map[TDM_SLOTS] = { 0, 1, 2, 3, 4, 5, 6, 7 };   /* IS-08: slot <- stream channel */
static uint16_t s_jb_tag[JB_FRAMES];             /* media time >> 12 (the index holds the low 12 bits) */
#define JB_TAG(m) ((uint16_t)((m) >> 12))
static uint32_t s_rx_pkts, s_rx_late, s_rx_early, s_rx_seqerr, s_rx_bad, s_t_rx_last;
static uint16_t s_rx_seq;
static volatile uint32_t s_play_m;          /* media time being played out now */
static uint32_t s_t_choose;

/* ---- playout ---- */
static uint64_t s_po_w;
static uint32_t s_po_mseq, s_po_resync, s_po_hit, s_po_miss;
static uint8_t  s_po_on;
/* Playout delay (media time -> output). Auto (default): starts at 3 ms and grows to the worst
 * arrival seen + 3 ms. A PC sender (FreeAES67) sends a whole ASIO buffer at once, so its packets
 * arrive up to buffer + 1 ms after their media time. Ed<ms> = fixed, Ed0 = auto again. */
#define DELAY_AUTO_START 3u
static uint32_t s_delay_ms = DELAY_AUTO_START;
static uint8_t  s_delay_auto = 1, s_delay_learned;
static uint32_t s_need_60, s_win_60;           /* delay needed in the current minute, 2-s windows counted */
static uint8_t  s_diag;                         /* console Eg1: log RX gaps and late packets */
/* receive control by NMOS IS-05 (nmos.c): a fixed session from the PATCHed SDP */
static sess_t   s_rx_fixed;
static uint8_t  s_rx_fixed_on;
static char     s_rx_sender[40];
/* arrival of the last sample of each packet, frames after its media time (window of 2 s) */
static int32_t  s_arr_min, s_arr_max, s_arr_min_w = 0x7FFFFFFF, s_arr_max_w = -0x7FFFFFFF;
static uint32_t s_arr_t;

static inline uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static inline uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static inline void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

static void shm_str(volatile char *d, const char *s, int n)
{
    int i = 0;
    for (; i < n - 1 && s[i]; i++) d[i] = s[i];
    d[i] = 0;
}

int Aes67_Active(void) { return s_active; }
int Aes67_TxOn(void) { return s_tx_on; }
const char *Aes67_TxName(void) { return s_tx_name; }
const char *Aes67_TxSdp(void) { return s_sdp; }
uint32_t Aes67_TxSdpSeq(void) { return s_sdp_seq; }

/* ================================================================== SDP */
static void sdp_build(void)
{
    uint8_t gm[8];
    Ptp_GmId(gm);
    uint32_t rate = SHM.sample_rate;
    char pt[12];                                    /* packet time in ms, e.g. "1", "0.25", "0.125" */
    {
        uint32_t us = PKT_FRAMES * 1000000u / rate;
        if (us % 1000u == 0) snprintf(pt, sizeof(pt), "%lu", (unsigned long)(us / 1000u));
        else if (us % 100u == 0) snprintf(pt, sizeof(pt), "%lu.%lu", (unsigned long)(us / 1000u), (unsigned long)(us % 1000u / 100u));
        else if (us % 10u == 0) snprintf(pt, sizeof(pt), "%lu.%02lu", (unsigned long)(us / 1000u), (unsigned long)(us % 1000u / 10u));
        else snprintf(pt, sizeof(pt), "%lu.%03lu", (unsigned long)(us / 1000u), (unsigned long)(us % 1000u));
    }
    uint32_t sid = (uint32_t)g_net.mac[2] << 24 | (uint32_t)g_net.mac[3] << 16 | (uint32_t)g_net.mac[4] << 8 | g_net.mac[5];
    s_sdp_ver++;
    snprintf(s_sdp, sizeof(s_sdp),
             "v=0\r\n"
             "o=- %lu %lu IN IP4 %s\r\n"
             "s=%s\r\n"
             "c=IN IP4 %s/15\r\n"
             "t=0 0\r\n"
             "a=clock-domain:PTPv2 %u\r\n"
             "m=audio %u RTP/AVP %u\r\n"
             "i=%s\r\n"
             "a=rtpmap:%u L24/%lu/%u\r\n"
             "a=sync-time:0\r\n"
             "a=framecount:%u\r\n"
             "a=ptime:%s\r\n"
             "a=maxptime:%s\r\n"
             "a=mediaclk:direct=0\r\n"
             "a=ts-refclk:ptp=IEEE1588-2008:%02X-%02X-%02X-%02X-%02X-%02X-%02X-%02X:%u\r\n"
             "a=recvonly\r\n",
             (unsigned long)sid, (unsigned long)s_sdp_ver, Net_IpStr(g_net.ip), s_tx_name,
             Net_IpStr(s_tx_group), Ptp_Domain(), RTP_PORT, RTP_PT, s_tx_ch == 8 ? "In 1, In 2, Line 1-6" : "In 1, In 2",
             RTP_PT, (unsigned long)rate, s_tx_ch, PKT_FRAMES,
             pt, pt, gm[0], gm[1], gm[2], gm[3], gm[4], gm[5], gm[6], gm[7], Ptp_Domain());
    s_sdp_seq++;
}

/* minimal SDP parser (first audio stream) */
static int sdp_parse(const char *t, uint32_t len, sess_t *d)
{
    memset(d, 0, sizeof(*d));
    int in_audio = 0, saw_audio = 0, pt = -1, rtpmap = 0;
    const char *end = t + len;
    while (t < end)
    {
        const char *e = t;
        while (e < end && *e != '\r' && *e != '\n') e++;
        uint32_t n = (uint32_t)(e - t);
        char line[128];
        if (n >= sizeof(line)) n = sizeof(line) - 1;
        memcpy(line, t, n);
        line[n] = 0;
        t = e;
        while (t < end && (*t == '\r' || *t == '\n')) t++;
        if (n < 2 || line[1] != '=') continue;
        char k = line[0];
        const char *v = line + 2;
        if (k == 'm')
        {
            if (saw_audio) break;
            if (!strncmp(v, "audio ", 6))
            {
                in_audio = saw_audio = 1;
                d->port = (uint16_t)atoi(v + 6);
                const char *s = strstr(v, "RTP/AVP ");
                pt = s ? atoi(s + 8) : -1;
                d->pt = (uint8_t)pt;
            }
            else in_audio = 0;
            continue;
        }
        if (saw_audio && !in_audio) continue;
        if (k == 's') { strncpy(d->name, v, sizeof(d->name) - 1); }
        else if (k == 'c' && !strncmp(v, "IN IP4 ", 7))
        {
            unsigned a, b, c, dd;
            if (sscanf(v + 7, "%u.%u.%u.%u", &a, &b, &c, &dd) == 4) d->mcast = IP4(a, b, c, dd);
        }
        else if (k == 'a')
        {
            if (!strncmp(v, "rtpmap:", 7))
            {
                int p = atoi(v + 7);
                const char *s = strchr(v, ' ');
                if (s && (pt < 0 || p == pt))
                {
                    s++;
                    if (!strncmp(s, "L24/", 4)) d->bps = 3;
                    else if (!strncmp(s, "L16/", 4)) d->bps = 2;
                    const char *r = strchr(s, '/');
                    if (r)
                    {
                        d->rate = (uint32_t)atol(r + 1);
                        const char *c = strchr(r + 1, '/');
                        d->ch = (uint8_t)(c ? atoi(c + 1) : 1);
                    }
                    rtpmap = 1;
                }
            }
            else if (!strncmp(v, "ptime:", 6))
            {
                const char *s = v + 6;
                uint32_t ip = (uint32_t)atoi(s) * 1000u;
                const char *dot = strchr(s, '.');
                if (dot) { uint32_t f = 100u; for (dot++; *dot >= '0' && *dot <= '9' && f; dot++, f /= 10u) ip += (uint32_t)(*dot - '0') * f; }
                d->ptime_us = (uint16_t)ip;
            }
            else if (!strncmp(v, "mediaclk:", 9))
            {
                const char *s = strstr(v, "direct=");
                if (s) d->ts_off = (uint32_t)strtoul(s + 7, 0, 10);
            }
        }
    }
    return saw_audio && rtpmap && d->bps && d->mcast && d->ch && d->rate;
}

/* ================================================================== SAP */
static void sap_send(int del)
{
    if (!g_net.ip) return;
    Net_UdpSetTtl(15);
    uint8_t *p = Net_UdpBegin(SAP_GROUP, SAP_PORT, SAP_PORT);
    if (!p) return;
    p[0] = (uint8_t)(0x20 | (del ? 0x04 : 0));
    p[1] = 0;
    wr16(p + 2, s_sap_hash);
    wr32(p + 4, g_net.ip);
    static const char type[] = "application/sdp";
    memcpy(p + 8, type, sizeof(type));
    uint32_t n = 8 + sizeof(type);
    uint32_t l;
    if (del)                                 /* deletion: the o= line identifies the session */
    {
        const char *o = strstr(s_sdp, "o=");
        const char *e = o ? strstr(o, "\r\n") : 0;
        l = (o && e) ? (uint32_t)(e + 2 - o) : 0;
        if (l) memcpy(p + n, o, l);
    }
    else
    {
        l = (uint32_t)strlen(s_sdp);
        memcpy(p + n, s_sdp, l);
    }
    Net_UdpSend(n + l, 0);
}

static void sap_rx(const udp_info_t *u, const uint8_t *d, uint32_t len)
{
    (void)u;
    if (len < 8 || (d[0] >> 5) != 1 || (d[0] & 0x13)) return;     /* v1, IPv4, not encrypted/compressed */
    int del = (d[0] & 0x04) != 0;
    uint32_t hdr = 8u + (uint32_t)d[1] * 4u;
    if (hdr >= len) return;
    uint16_t hash = rd16(d + 2);
    uint32_t orig = rd32(d + 4);
    if (orig == g_net.ip) return;
    const char *t = (const char *)d + hdr;
    uint32_t n = len - hdr;
    if (n >= 3 && strncmp(t, "v=0", 3))                            /* payload type string */
    {
        uint32_t k = 0;
        while (k < n && t[k]) k++;
        if (k >= n) return;
        t += k + 1; n -= k + 1;
    }
    int idx = -1, fr = -1;
    for (int i = 0; i < NSESS; i++)
    {
        if (s_sess[i].used && s_sess[i].src_ip == orig && s_sess[i].hash == hash) idx = i;
        if (!s_sess[i].used && fr < 0) fr = i;
    }
    if (del) { if (idx >= 0) { printf("AES67: session '%s' deleted\r\n", s_sess[idx].name); s_sess[idx].used = 0; } return; }
    sess_t s;
    if (!sdp_parse(t, n, &s)) return;
    s.used = 1; s.src_ip = orig; s.hash = hash; s.t_last = Sys_Ms();
    if (idx < 0)
    {
        if (fr < 0) return;
        idx = fr;
        printf("AES67: found '%s' %s:%u %u ch %s/%lu from %s\r\n", s.name, Net_IpStr(s.mcast), s.port, s.ch,
               s.bps == 3 ? "L24" : "L16", (unsigned long)s.rate, Net_IpStr(orig));
    }
    s_sess[idx] = s;
}

/* ================================================================== RX */
static void rx_stop(void)
{
    if (!s_rx_on) return;
    Net_Leave(s_rxs.mcast);
    s_rx_on = 0;
    printf("AES67: rx stopped\r\n");
    shm_str(SHM.rx_name, "", sizeof(SHM.rx_name));
}

static void rtp_rx(const udp_info_t *u, const uint8_t *d, uint32_t len);

static void rx_start(const sess_t *s)
{
    rx_stop();
    s_rxs = *s;
    for (uint32_t i = 0; i < JB_FRAMES; i++) s_jb_tag[i] = (uint16_t)(JB_TAG(s_play_m) + 0x8000u);
    s_rx_pkts = s_rx_late = s_rx_early = s_rx_seqerr = s_rx_bad = 0;
    s_arr_min_w = 0x7FFFFFFF; s_arr_max_w = -0x7FFFFFFF;
    s_arr_t = Sys_Ms() + 2000u;
    if (s_delay_auto) s_delay_ms = DELAY_AUTO_START;     /* new stream: learn its arrival again */
    s_delay_learned = 0;
    Net_UdpBind(s->port, rtp_rx);
    Net_Join(s->mcast);
    s_rx_on = 1;
    s_t_rx_last = Sys_Ms();
    shm_str(SHM.rx_name, s->name, sizeof(SHM.rx_name));
    printf("AES67: receiving '%s' (%s:%u, %u ch)\r\n", s->name, Net_IpStr(s->mcast), s->port, s->ch);
}

static void rtp_rx(const udp_info_t *u, const uint8_t *d, uint32_t len)
{
    if (!s_rx_on || u->dst_ip != s_rxs.mcast || u->dst_port != s_rxs.port) return;
    if (len < 12 || (d[0] >> 6) != 2) { s_rx_bad++; return; }
    uint32_t h = 12u + (uint32_t)(d[0] & 15) * 4u;
    if (d[0] & 0x10) { if (len < h + 4) { s_rx_bad++; return; } h += 4u + (uint32_t)rd16(d + h + 2) * 4u; }
    if (len < h) { s_rx_bad++; return; }
    uint16_t seq = rd16(d + 2);
    if (s_rx_pkts && seq != (uint16_t)(s_rx_seq + 1)) s_rx_seqerr++;
    s_rx_seq = seq;
    s_rx_pkts++;
    s_t_rx_last = Sys_Ms();
    uint32_t m = rd32(d + 4) - s_rxs.ts_off;
    uint32_t bpf = (uint32_t)s_rxs.ch * s_rxs.bps;
    uint32_t nf = (len - h) / bpf;
    int32_t dist = (int32_t)(m - s_play_m);
    {
        int32_t arr = -(dist + (int32_t)nf) + (int32_t)(SHM.sample_rate / 1000u * s_delay_ms);
        {                                                         /* diagnostic: gaps between packets */
            static uint32_t t_prev, rxf_prev;
            uint32_t t = Sys_Ticks();
            if (s_diag && t_prev && t - t_prev > 100u)
                printf("AES67: %lu ms rx gap %lu.%lu ms before seq %u (eth frames in gap %lu)\r\n", (unsigned long)Sys_Ms(),
                       (unsigned long)((t - t_prev) / 10u), (unsigned long)((t - t_prev) % 10u), seq,
                       (unsigned long)(g_eth_stats.rx_frames - rxf_prev - 1u));
            t_prev = t;
            rxf_prev = g_eth_stats.rx_frames;
        }
        if (s_diag && arr > (int32_t)(SHM.sample_rate / 100u))   /* > 10 ms: diagnostic */
        {
            static uint32_t t_log;
            if (Sys_Due(Sys_Ms(), t_log))
            {
                t_log = Sys_Ms() + 200u;
                printf("AES67: %lu ms seq %u late %ld us (m %lu play %lu, mclk seq %lu)\r\n", (unsigned long)Sys_Ms(), seq,
                       (long)(arr * 1000 / (int32_t)(SHM.sample_rate / 1000u)), (unsigned long)m, (unsigned long)s_play_m,
                       (unsigned long)Mclk_Seq());
            }
        }
        if (arr < s_arr_min_w) s_arr_min_w = arr;
        if (arr > s_arr_max_w && arr < (int32_t)(JB_FRAMES / 2u)) s_arr_max_w = arr;   /* stalls: not learnable */
        if (Sys_Due(s_t_rx_last, s_arr_t))
        {
            s_arr_t = s_t_rx_last + 2000u;
            s_arr_min = s_arr_min_w; s_arr_max = s_arr_max_w;
            s_arr_min_w = 0x7FFFFFFF; s_arr_max_w = -0x7FFFFFFF;
            uint32_t fpm = SHM.sample_rate / 1000u;
            uint32_t need = (uint32_t)(s_arr_max > 0 ? s_arr_max : 0) / fpm + 3u;   /* ms, rounded up + 2 ms margin */
            uint32_t lim = JB_FRAMES / 2u / fpm;
            if (need > lim) need = lim;
            /* shrink: after 30 windows (60 s) the delay follows the worst window of that minute
             * (one short glitch when it moves), so a single hiccup does not cost latency forever */
            if (need > s_need_60) s_need_60 = need;
            if (++s_win_60 >= 30)
            {
                if (s_delay_auto && s_delay_learned && s_need_60 + 1u < s_delay_ms)
                {
                    printf("AES67: playout delay %lu -> %lu ms (worst arrival of the last minute)\r\n",
                           (unsigned long)s_delay_ms, (unsigned long)s_need_60);
                    s_delay_ms = s_need_60;
                }
                s_win_60 = 0;
                s_need_60 = 0;
            }
            /* the start-up transient of the media clock inflates the arrival times: learn again
             * once, when the media clock locks for the first time on this stream */
            if (s_delay_auto && Mclk_Locked() && !s_delay_learned) { s_delay_learned = 1; s_delay_ms = DELAY_AUTO_START; }
            if (s_delay_auto && s_rx_pkts > 2000u && need > s_delay_ms)
            {
                printf("AES67: playout delay %lu -> %lu ms (packets arrive up to %ld us late)\r\n",
                       (unsigned long)s_delay_ms, (unsigned long)need, (long)(s_arr_max * 1000 / (int32_t)fpm));
                s_delay_ms = need;
            }
        }
    }
    if (dist + (int32_t)nf < 0) { s_rx_late++; return; }
    if (dist > (int32_t)JB_FRAMES - 64) { s_rx_early++; return; }
    const uint8_t *p = d + h;
    int ident = 1;                                  /* channel map (IS-08): output slot c <- stream channel s_map[c] */
    for (uint32_t c = 0; c < TDM_SLOTS; c++) if (s_map[c] != c) ident = 0;
    uint32_t nch = s_rxs.ch < TDM_SLOTS ? s_rxs.ch : TDM_SLOTS;
    for (uint32_t k = 0; k < nf; k++, m++, p += bpf)
    {
        uint32_t i = m & (JB_FRAMES - 1u);
        uint8_t *o = s_jb[i];
        if (ident && s_rxs.bps == 3)
        {
            memcpy(o, p, nch * 3u);
            if (nch < TDM_SLOTS) memset(o + 3 * nch, 0, (TDM_SLOTS - nch) * 3u);
        }
        else
            for (uint32_t c = 0; c < TDM_SLOTS; c++, o += 3)
            {
                uint32_t sc = s_map[c];
                if (sc >= s_rxs.ch) { o[0] = o[1] = o[2] = 0; continue; }
                const uint8_t *q = p + sc * s_rxs.bps;
                o[0] = q[0]; o[1] = q[1]; o[2] = s_rxs.bps == 3 ? q[2] : 0;
            }
        s_jb_tag[i] = JB_TAG(m);
    }
}

/* IS-08 channel map: output slot 0..7 <- stream channel (0-based) or AES67_MAP_OFF */
void Aes67_SetMap(int out, int in_ch)
{
    if (out < 0 || out >= TDM_SLOTS) return;
    s_map[out] = (uint8_t)(in_ch < 0 || in_ch > 254 ? AES67_MAP_OFF : in_ch);
}
int Aes67_GetMap(int out) { return (out < 0 || out >= TDM_SLOTS || s_map[out] == AES67_MAP_OFF) ? -1 : s_map[out]; }
int Aes67_RxChannels(void) { return s_rx_on ? s_rxs.ch : (s_rx_fixed_on ? s_rx_fixed.ch : 0); }

static void rx_choose(void)
{
    uint32_t now = Sys_Ms();
    for (int i = 0; i < NSESS; i++)             /* SAP timeout (5 min), unless it is playing */
        if (s_sess[i].used && Sys_Due(now, s_sess[i].t_last + 300000u) &&
            !(s_rx_on && s_sess[i].src_ip == s_rxs.src_ip && s_sess[i].hash == s_rxs.hash))
            s_sess[i].used = 0;
    if (s_rx_fixed_on)                           /* connected by an NMOS controller */
    {
        const sess_t *f = &s_rx_fixed;
        if (f->rate != SHM.sample_rate) { rx_stop(); return; }
        if (!s_rx_on || f->mcast != s_rxs.mcast || f->port != s_rxs.port || f->ch != s_rxs.ch ||
            f->bps != s_rxs.bps || f->ts_off != s_rxs.ts_off)
            rx_start(f);
        return;
    }
    if (!strcmp(s_rx_want, "-")) { rx_stop(); return; }
    int pick = -1;
    for (int i = 0; i < NSESS && pick < 0; i++)
    {
        const sess_t *s = &s_sess[i];
        if (!s->used || s->rate != SHM.sample_rate) continue;
        if (s_rx_want[0] ? !strcmp(s->name, s_rx_want) : 1) pick = i;
    }
    if (pick < 0)
    {
        if (s_rx_on)                             /* current session gone (deleted / timed out) */
        {
            int still = 0;
            for (int i = 0; i < NSESS; i++)
                if (s_sess[i].used && s_sess[i].src_ip == s_rxs.src_ip && s_sess[i].hash == s_rxs.hash) still = 1;
            if (!still || s_rxs.rate != SHM.sample_rate) rx_stop();
        }
        return;
    }
    const sess_t *s = &s_sess[pick];
    if (s_rx_on && s->mcast == s_rxs.mcast && s->port == s_rxs.port && s->ch == s_rxs.ch &&
        s->bps == s_rxs.bps && s->ts_off == s_rxs.ts_off)
    {
        s_rxs.t_last = s->t_last;
        return;
    }
    rx_start(s);
}

/* NMOS IS-05: connect the receiver to the stream in this SDP (0 = ok, <0 = unusable SDP) */
int Aes67_RxConnect(const char *sdp, uint32_t len, const char *sender_id)
{
    sess_t t;
    if (!sdp_parse(sdp, len, &t)) return -1;
    if (t.rate != SHM.sample_rate) return -2;
    t.used = 1;
    if (!t.name[0]) strcpy(t.name, "NMOS stream");
    s_rx_fixed = t;
    s_rx_fixed_on = 1;
    strncpy(s_rx_sender, sender_id ? sender_id : "", sizeof(s_rx_sender) - 1);
    s_rx_sender[sizeof(s_rx_sender) - 1] = 0;
    s_t_choose = Sys_Ms();
    printf("AES67: NMOS connect '%s' %s:%u\r\n", t.name, Net_IpStr(t.mcast), t.port);
    return 0;
}

void Aes67_RxDisconnect(void)
{
    s_rx_fixed_on = 0;
    s_rx_sender[0] = 0;
    strcpy(s_rx_want, "-");
    s_t_choose = Sys_Ms();
    printf("AES67: NMOS disconnect\r\n");
}

/* receiver state for NMOS: enabled, group, port, sender id ("" = unknown) */
int Aes67_RxState(uint32_t *mcast, uint16_t *port, const char **sender)
{
    *mcast = s_rx_on ? s_rxs.mcast : 0;
    *port = s_rx_on ? s_rxs.port : 0;
    *sender = s_rx_fixed_on ? s_rx_sender : "";
    return s_rx_fixed_on || (s_rx_on && strcmp(s_rx_want, "-"));
}

uint32_t Aes67_TxGroup(void) { return s_tx_group; }
int Aes67_TxChannels(void) { return s_tx_ch; }

/* ================================================================== playout -> TDM TX ring */
static void playout(void)
{
    uint32_t *ring = TdmLink_TxRing();
    uint64_t rd = Mclk_TxFrames();
    if (!s_po_on || s_po_mseq != Mclk_Seq() || s_po_w < rd + 2 || s_po_w > rd + TDM_FRAMES - 4)
    {
        if (s_po_on) s_po_resync++;
        s_po_w = rd + PO_LEAD;
        s_po_mseq = Mclk_Seq();
        s_po_on = 1;
    }
    uint32_t delay = SHM.sample_rate / 1000u * s_delay_ms;
    int valid = Mclk_Valid() && s_rx_on;
    while (s_po_w < rd + PO_LEAD)
    {
        uint32_t *o = &ring[(uint32_t)(s_po_w % TDM_FRAMES) * TDM_SLOTS];
        if (valid)
        {
            uint32_t m = Mclk_TxMedia(s_po_w) - delay;
            uint32_t i = m & (JB_FRAMES - 1u);
            s_play_m = m;
            if (s_jb_tag[i] == JB_TAG(m))
            {
                const uint8_t *q = s_jb[i];
                for (uint32_t c = 0; c < TDM_SLOTS; c++, q += 3)
                    o[c] = (uint32_t)q[0] << 24 | (uint32_t)q[1] << 16 | (uint32_t)q[2] << 8;
                s_po_hit++;
            }
            else { memset(o, 0, TDM_SLOTS * 4); s_po_miss++; }
        }
        else memset(o, 0, TDM_SLOTS * 4);
        s_po_w++;
    }
}

/* ================================================================== TX */
static void tx_packet(uint64_t f0)
{
    Net_UdpSetTtl(15);
    Net_UdpSetDscp(34);
    uint8_t *p = Net_UdpBegin(s_tx_group, RTP_PORT, RTP_PORT);
    if (!p) { s_tx_drop++; return; }
    p[0] = 0x80;
    p[1] = RTP_PT;
    wr16(p + 2, s_seq++);
    wr32(p + 4, Mclk_RxMedia(f0));
    wr32(p + 8, s_ssrc);
    uint8_t *o = p + 12;
    const uint16_t *rx = TdmLink_RxRing();
    for (uint32_t k = 0; k < PKT_FRAMES; k++)
    {
        const uint16_t *src = &rx[(uint32_t)((f0 + k) % TDM_FRAMES) * TDM_SLOTS * 2u];
        for (uint32_t s = 0; s < s_tx_ch; s++, src += 2)
        {
            o[0] = (uint8_t)(src[0] >> 8);
            o[1] = (uint8_t)src[0];
            o[2] = (uint8_t)(src[1] >> 8);
            o += 3;
        }
    }
    Net_UdpSend(12u + PKT_FRAMES * s_tx_ch * 3u, 0);
    s_tx_pkts++;
}

static void tx_poll(void)
{
    if (!s_tx_on || !Mclk_Valid()) return;
    uint64_t avail = Mclk_RxFrames();
    if (s_tx_mseq != Mclk_Seq() || avail + PKT_FRAMES < s_tx_next || avail > s_tx_next + TDM_FRAMES - 16)
    {
        uint32_t m = Mclk_RxMedia(avail);
        s_tx_next = avail + (PKT_FRAMES - m % PKT_FRAMES) % PKT_FRAMES;   /* packets on media-time multiples of 48 */
        s_tx_mseq = Mclk_Seq();
        s_tx_resync++;
    }
    for (int n = 0; n < 4 && avail >= s_tx_next + PKT_FRAMES; n++)
    {
        tx_packet(s_tx_next);
        s_tx_next += PKT_FRAMES;
    }
}

static void tx_start(void)
{
    s_tx_group = IP4(239, 69, (g_net.ip >> 8) & 255, g_net.ip & 255);
    s_sdp_key_ip = g_net.ip;
    s_sdp_key_gm = Ptp_GmSeq();
    s_sdp_key_rate = SHM.sample_rate;
    s_sdp_key_pkt = s_pkt_frames;
    s_tx_ch = Eth_LinkUp() >= 100 ? 8 : 2;
    sdp_build();
    s_tx_on = 1;
    s_tx_mseq = ~0u;
    s_sap_n = 0;
    s_t_sap = Sys_Ms();
    shm_str(SHM.tx_name, s_tx_name, sizeof(SHM.tx_name));
    printf("AES67: sending '%s' to %s:%u\r\n", s_tx_name, Net_IpStr(s_tx_group), RTP_PORT);
}

static void tx_stop(void)
{
    if (!s_tx_on) return;
    sap_send(1);
    s_tx_on = 0;
    shm_str(SHM.tx_name, "", sizeof(SHM.tx_name));
    printf("AES67: sending stopped\r\n");
}

/* ================================================================== RTSP (RAVENNA session description) */
static uint32_t rtsp_rx(tcp_conn_t *c, const uint8_t *req, uint32_t len)
{
    const char *r = (const char *)req;
    uint32_t end = 0;
    for (uint32_t i = 0; i + 3 < len; i++) if (!memcmp(r + i, "\r\n\r\n", 4)) { end = i + 4; break; }
    if (!end) return len >= TCP_REQ_MAX ? len : 0;
    char cseq[16] = "0";
    for (uint32_t i = 0; i + 5 < end; i++)
        if ((r[i] == 'C' || r[i] == 'c') && !strncmp(r + i + 1, "Seq:", 4))
        {
            uint32_t k = i + 5, n = 0;
            while (k < end && r[k] == ' ') k++;
            while (k < end && r[k] >= '0' && r[k] <= '9' && n < sizeof(cseq) - 1) cseq[n++] = r[k++];
            cseq[n] = 0;
            break;
        }
    static char out[1400];
    int n;
    if (!strncmp(r, "DESCRIBE ", 9) && s_tx_on)
    {
        uint32_t sl = (uint32_t)strlen(s_sdp);
        n = snprintf(out, sizeof(out), "RTSP/1.0 200 OK\r\nCSeq: %s\r\nContent-Type: application/sdp\r\n"
                     "Content-Length: %lu\r\n\r\n", cseq, (unsigned long)sl);
        if (n + sl < sizeof(out)) { memcpy(out + n, s_sdp, sl); n += (int)sl; }
    }
    else if (!strncmp(r, "DESCRIBE ", 9))
        n = snprintf(out, sizeof(out), "RTSP/1.0 404 Not Found\r\nCSeq: %s\r\n\r\n", cseq);
    else if (!strncmp(r, "OPTIONS ", 8))
        n = snprintf(out, sizeof(out), "RTSP/1.0 200 OK\r\nCSeq: %s\r\nPublic: DESCRIBE, OPTIONS\r\n\r\n", cseq);
    else
        n = snprintf(out, sizeof(out), "RTSP/1.0 501 Not Implemented\r\nCSeq: %s\r\n\r\n", cseq);
    Net_TcpSend(c, out, (uint32_t)n);
    return end;
}

/* ================================================================== API */
void Aes67_Init(void)
{
    snprintf(s_tx_name, sizeof(s_tx_name), "%s Out", g_net.host);
    s_ssrc = (uint32_t)g_net.mac[3] << 24 | (uint32_t)g_net.mac[4] << 16 | (uint32_t)g_net.mac[5] << 8 | 0x67u;
    s_sap_hash = (uint16_t)(g_net.mac[4] << 8 | g_net.mac[5]);
    s_seq = (uint16_t)(s_ssrc >> 7);
    Net_UdpBind(SAP_PORT, sap_rx);
    Net_Join(SAP_GROUP);
    Net_TcpListen(RTSP_PORT, rtsp_rx);
}

void Aes67_Poll(void)
{
    uint32_t now = Sys_Ms();
    int want = SHM.audio_src == AUDIO_SRC_AES67;
    if (want != s_active)
    {
        s_active = (uint8_t)want;
        s_po_on = 0;
        Mclk_Steer(want);
        printf("AES67: network audio %s\r\n", want ? "ON" : "off");
        Usb_SetNetMode(want);                 /* USB audio off while network audio is selected */
        if (!want) { tx_stop(); rx_stop(); }
    }
    int ready = Net_Ready();
    if (s_active && ready && !s_tx_on && Mclk_Valid()) tx_start();
    if (s_tx_on && (!ready || !s_active)) tx_stop();
    if (s_tx_on && (g_net.ip != s_sdp_key_ip || Ptp_GmSeq() != s_sdp_key_gm || SHM.sample_rate != s_sdp_key_rate || s_pkt_frames != s_sdp_key_pkt ||
                    (Eth_LinkUp() >= 100 ? 8 : 2) != s_tx_ch))
    {
        sap_send(1);                             /* address / grandmaster / rate changed */
        s_tx_on = 0;
        tx_start();
    }
    if (s_tx_on && Sys_Due(now, s_t_sap))
    {
        sap_send(0);
        s_t_sap = now + (s_sap_n < 3 ? 2000u : 30000u);
        if (s_sap_n < 3) s_sap_n++;
    }
    if (s_active && ready && Sys_Due(now, s_t_choose)) { s_t_choose = now + 500; rx_choose(); }
    if (s_rx_on && (!ready || !s_active)) rx_stop();
    if (s_active) playout();
    tx_poll();

    uint32_t f = 0;
    if (Eth_LinkUp()) f |= NETF_LINK | ((uint32_t)Eth_LinkUp() << 8);   /* bits 8-15: Mbit/s */
    if (g_net.ip) f |= NETF_ADDR;
    if (Ptp_State() == PTP_SLAVE) f |= NETF_PTP_SLAVE;
    if (Ptp_State() == PTP_MASTER) f |= NETF_PTP_MASTER;
    if (Ptp_Locked()) f |= NETF_PTP_LOCKED;
    if (Mclk_Locked()) f |= NETF_MCLK_LOCKED;
    if (s_rx_on && !Sys_Due(now, s_t_rx_last + 500u) && s_rx_pkts) f |= NETF_RX_ACTIVE;
    if (s_tx_on) f |= NETF_TX_ON;
    SHM.net_flags = f;
    SHM.net_ip = g_net.ip;
    SHM.ptp_offset_ns = Ptp_OffsetNs();
}

void Aes67_PrintStatus(void)
{
    printf("AES67 %s, tx %s %lu pkts (drop %lu, resync %lu), playout delay %lu ms%s, hit %lu miss %lu resync %lu\r\n",
           s_active ? "ON" : "off", s_tx_on ? Net_IpStr(s_tx_group) : "off", (unsigned long)s_tx_pkts,
           (unsigned long)s_tx_drop, (unsigned long)s_tx_resync, (unsigned long)s_delay_ms, s_delay_auto ? " auto" : "",
           (unsigned long)s_po_hit, (unsigned long)s_po_miss, (unsigned long)s_po_resync);
    if (s_rx_on)
    {
        uint32_t fpm = SHM.sample_rate / 1000u;
        printf("    rx '%s'%s %s:%u %u ch: %lu pkts, seq err %lu, late %lu, early %lu, bad %lu\r\n", s_rxs.name,
               s_rx_fixed_on ? " (NMOS)" : "", Net_IpStr(s_rxs.mcast), s_rxs.port, s_rxs.ch, (unsigned long)s_rx_pkts,
               (unsigned long)s_rx_seqerr, (unsigned long)s_rx_late, (unsigned long)s_rx_early, (unsigned long)s_rx_bad);
        printf("    arrival (last sample of a packet) %ld..%ld us after its media time (last 2 s)\r\n",
               (long)(s_arr_min * 1000 / (int32_t)fpm), (long)(s_arr_max * 1000 / (int32_t)fpm));
    }
    else printf("    rx off (want '%s')\r\n", s_rx_want);
}

static void list_sessions(void)
{
    int n = 0;
    for (int i = 0; i < NSESS; i++)
    {
        const sess_t *s = &s_sess[i];
        if (!s->used) continue;
        printf("  %d: '%s' %s:%u %u ch %s/%lu ptime %u us offset %lu from %s%s\r\n", i, s->name, Net_IpStr(s->mcast),
               s->port, s->ch, s->bps == 3 ? "L24" : "L16", (unsigned long)s->rate, s->ptime_us,
               (unsigned long)s->ts_off, Net_IpStr(s->src_ip),
               (s_rx_on && s->src_ip == s_rxs.src_ip && s->hash == s_rxs.hash) ? "  <- receiving" : "");
        n++;
    }
    if (!n) printf("  (no SAP sessions)\r\n");
}

/* console (V3F 'E' + text + Enter):
 *   E        status            El      list SAP sessions
 *   Er<n>    receive session n Er      auto              Er-   receive off
 *   Ed<ms>   playout delay     Ep<n>   PTP priority1     Ea<0|1|2> audio source (none/USB/AES67) */
void Aes67_Command(const char *c)
{
    switch (c[0])
    {
    case 'l': list_sessions(); return;
    case 'r':
        if (c[1] == '-') strcpy(s_rx_want, "-");
        else if (c[1] >= '0' && c[1] <= '9')
        {
            int i = atoi(c + 1);
            if (i < NSESS && s_sess[i].used) strncpy(s_rx_want, s_sess[i].name, sizeof(s_rx_want) - 1);
            else { printf("no session %d\r\n", i); return; }
        }
        else s_rx_want[0] = 0;
        s_rx_fixed_on = 0;                       /* console choice overrides NMOS */
        s_t_choose = Sys_Ms();
        printf("AES67: receive '%s'\r\n", s_rx_want[0] ? s_rx_want : "(auto)");
        return;
    case 'd':
    {
        int ms = atoi(c + 1);
        if (ms == 0) s_delay_auto = 1;
        else if (ms >= 1 && ms <= 40) { s_delay_ms = (uint32_t)ms; s_delay_auto = 0; }
        printf("AES67: playout delay %lu ms%s\r\n", (unsigned long)s_delay_ms, s_delay_auto ? " (auto)" : "");
        return;
    }
    case 'p': Ptp_SetPriority1((uint8_t)atoi(c + 1)); printf("PTP: priority1 %d\r\n", atoi(c + 1)); return;
    case 'a': SHM.audio_src = (uint32_t)atoi(c + 1); return;
    case 'x': Eth_PhyCmd(atoi(c + 1)); return;
    case 'n': Nmos_Log(atoi(c + 1)); return;
    case 'g': s_diag = (uint8_t)atoi(c + 1); g_net_diag = s_diag; return;
    case 't':
    {
        int f = atoi(c + 1);
        if (f == 48 || f == 24 || f == 12 || f == 6) s_pkt_frames = (uint32_t)f;
        printf("AES67: %lu frames per TX packet\r\n", (unsigned long)s_pkt_frames);
        return;
    }
    case 'q': Eth_SetPara((uint32_t)strtoul(c + 1, 0, 16)); return;
    case 'm':                                   /* MCU memory: Em<hex address> -> 8 words */
    {
        volatile uint32_t *p = (volatile uint32_t *)(strtoul(c + 1, 0, 16) & ~3ul);
        printf("%08lX:", (unsigned long)p);
        for (int i = 0; i < 8; i++) printf(" %08lX", (unsigned long)p[i]);
        printf("\r\n");
        return;
    }
    default: break;
    }
}
