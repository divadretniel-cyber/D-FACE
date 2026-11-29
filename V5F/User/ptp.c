/*
 * ptp.c - PTPv2 ordinary clock (see ptp.h).
 *
 * Slave: t1 (Sync origin / Follow_Up precise origin + correction), t2 = hardware RX timestamp,
 * t3 = hardware TX timestamp of our Delay_Req, t4 = master's receive timestamp in Delay_Resp.
 * offset = (t2 - t1) - delay, delay = ((t2 - t1) + (t4 - t3)) / 2 (filtered).
 * Servo: median of the last 5 offsets (rejects the outliers of software-timestamping masters
 * such as a PC), PI controller on the hardware clock frequency (addend), step if > 1 ms.
 * The media clock (mclk.c) follows the hardware clock; it is filtered much more.
 */
#include <string.h>
#include "debug.h"
#include "ptp.h"
#include "net.h"
#include "eth.h"
#include "systime.h"

#define PTP_GROUP      IP4(224, 0, 1, 129)
#define PORT_EVENT     319
#define PORT_GENERAL   320
#define LOG_SYNC       (-3)            /* master: 8 Sync/s */
#define LOG_ANNOUNCE   1               /* master: Announce every 2 s */
#define SYNC_MS        125u
#define ANNOUNCE_MS    2000u
#define TAI_START      1767225637u     /* 2026-01-01 00:00:37 TAI: start value of our own clock */

enum { M_SYNC = 0, M_DREQ = 1, M_FUP = 8, M_DRESP = 9, M_ANNOUNCE = 11 };
#define TAG(type, seq) (0x50000000u | (uint32_t)(type) << 16 | (seq))

typedef struct
{
    uint8_t  port[10];
    uint8_t  gm[8];
    uint8_t  p1, cls, acc, p2;
    uint16_t var, steps;
    int8_t   log_ann;
    uint8_t  used;
    uint32_t ip, t_last, count;
} fm_t;

typedef struct { uint8_t p1, cls, acc, p2; uint16_t var, steps; const uint8_t *gm, *port; } ds_t;

static uint8_t s_clk[8], s_port[10];
/* priority1 254: any other grandmaster wins (FreeAES67 uses 250). A PC master keeps its own clock
 * free-running (no steps), while a PC slave of ours keeps stepping because of its +/-1 ms software
 * timestamps - and every step is a click in its stream. Our slave servo + media clock filter the noise. */
static uint8_t s_state, s_domain = 0, s_p1 = 254, s_p2 = 254;
static const uint8_t s_cls = 248, s_acc = 0xFE;
static const uint16_t s_var = 0xFFFF;
static fm_t s_fm[4];
static int s_parent = -1;
static uint32_t s_t_listen, s_t_sync, s_t_ann, s_t_dreq, s_t_bmca;
static uint16_t s_seq_sync, s_seq_ann, s_seq_dreq;
static uint32_t s_gm_seq;
static uint8_t s_gm[8];

/* slave measurement state */
static uint16_t s_pend_seq;
static uint8_t  s_pend;                        /* two-step Sync waiting for its Follow_Up */
static int64_t  s_pend_t2, s_pend_corr;
static int64_t  s_ms_diff;                     /* last t2 - t1 */
static uint8_t  s_have_ms;
static int64_t  s_t3;
static uint16_t s_dreq_seq_sent;
static uint8_t  s_dreq_out, s_have_t3;
static int64_t  s_delay;                       /* filtered mean path delay */
static uint8_t  s_have_delay;
static int8_t   s_log_sync = LOG_SYNC, s_log_dreq = 0;

/* servo */
#define WIN 9                                  /* median window (noisy software-timestamp masters) */
static int64_t s_win[WIN];
static uint8_t s_win_n, s_servo, s_big, s_good;
static double  s_integral;
static int32_t s_off_f;
static uint8_t s_locked;
static uint32_t s_steps, s_samples;

/* ------------------------------------------------------------------ helpers */
static inline uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static inline uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static inline void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

static int64_t ts_ns(const eth_ts_t *t) { return (int64_t)t->sec * 1000000000ll + t->ns; }
static int64_t rd_ts(const uint8_t *p) { return (int64_t)rd32(p + 2) * 1000000000ll + rd32(p + 6); }   /* 48-bit s: low 32 used */
static void wr_ts(uint8_t *p, int64_t ns)
{
    wr16(p, 0);
    wr32(p + 2, (uint32_t)(ns / 1000000000ll));
    wr32(p + 6, (uint32_t)(ns % 1000000000ll));
}
static int64_t rd_corr(const uint8_t *h) { return (int64_t)(((uint64_t)rd32(h + 8) << 32) | rd32(h + 12)) >> 16; }

static void hdr(uint8_t *b, uint8_t type, uint16_t len, uint16_t flags, uint16_t seq, uint8_t ctrl, int8_t logi)
{
    memset(b, 0, 34);
    b[0] = type;
    b[1] = 2;
    wr16(b + 2, len);
    b[4] = s_domain;
    wr16(b + 6, flags);
    memcpy(b + 20, s_port, 10);
    wr16(b + 30, seq);
    b[32] = ctrl;
    b[33] = (uint8_t)logi;
}

static uint8_t *msg_begin(int event)
{
    Net_UdpSetTtl(1);
    Net_UdpSetDscp(46);
    return Net_UdpBegin(PTP_GROUP, event ? PORT_EVENT : PORT_GENERAL, event ? PORT_EVENT : PORT_GENERAL);
}

/* ------------------------------------------------------------------ BMCA */
static int ds_cmp(const ds_t *a, const ds_t *b)        /* <0: a better */
{
    if (a->p1 != b->p1) return a->p1 < b->p1 ? -1 : 1;
    if (a->cls != b->cls) return a->cls < b->cls ? -1 : 1;
    if (a->acc != b->acc) return a->acc < b->acc ? -1 : 1;
    if (a->var != b->var) return a->var < b->var ? -1 : 1;
    if (a->p2 != b->p2) return a->p2 < b->p2 ? -1 : 1;
    int c = memcmp(a->gm, b->gm, 8);
    if (c) return c;
    if (a->steps != b->steps) return a->steps < b->steps ? -1 : 1;
    return memcmp(a->port, b->port, 10);
}

static ds_t fm_ds(const fm_t *f)
{
    ds_t d = { f->p1, f->cls, f->acc, f->p2, f->var, (uint16_t)(f->steps + 1u), f->gm, f->port };
    return d;
}

static int fm_valid(const fm_t *f, uint32_t now)
{
    int8_t l = f->log_ann;
    if (l < -3) l = -3;
    if (l > 3) l = 3;
    uint32_t to = 3u * (l >= 0 ? (1000u << l) : (1000u >> -l));
    if (to < 3000u) to = 3000u;
    return f->used && f->count >= 2 && !Sys_Due(now, f->t_last + to);
}

static void servo_reset(void)
{
    s_servo = 0; s_win_n = 0; s_big = 0; s_good = 0; s_locked = 0;
    s_integral = 0;
    s_pend = 0; s_have_ms = 0; s_have_delay = 0; s_dreq_out = 0; s_have_t3 = 0;
}

static void set_gm(const uint8_t *gm)
{
    if (memcmp(gm, s_gm, 8)) { memcpy(s_gm, gm, 8); s_gm_seq++; }
}

static void become(uint8_t st, int parent)
{
    if (st == s_state && parent == s_parent) return;
    static const char *nm[] = { "init", "listening", "master", "slave" };
    s_state = st;
    s_parent = parent;
    servo_reset();
    if (st == PTP_MASTER)
    {
        Eth_PtpAdjFreq(0);
        set_gm(s_clk);
        s_t_sync = s_t_ann = Sys_Ms();
        printf("PTP: master (priority1 %u)\r\n", s_p1);
    }
    else if (st == PTP_SLAVE)
    {
        fm_t *f = &s_fm[parent];
        set_gm(f->gm);
        s_log_sync = LOG_SYNC;
        printf("PTP: slave of %02X%02X%02X.%02X%02X.%02X%02X%02X at %s (gm prio1 %u class %u)\r\n",
               f->port[0], f->port[1], f->port[2], f->port[3], f->port[4], f->port[5], f->port[6], f->port[7],
               Net_IpStr(f->ip), f->p1, f->cls);
    }
    else printf("PTP: %s\r\n", nm[st]);
}

static void bmca(uint32_t now)
{
    if (s_state == PTP_INIT) return;
    int best = -1;
    for (int i = 0; i < 4; i++)
    {
        if (!fm_valid(&s_fm[i], now)) continue;
        if (best < 0) { best = i; continue; }
        ds_t a = fm_ds(&s_fm[i]), b = fm_ds(&s_fm[best]);
        if (ds_cmp(&a, &b) < 0) best = i;
    }
    ds_t own = { s_p1, s_cls, s_acc, s_p2, s_var, 0, s_clk, s_port };
    if (best >= 0)
    {
        ds_t b = fm_ds(&s_fm[best]);
        if (ds_cmp(&b, &own) < 0) { become(PTP_SLAVE, best); return; }
    }
    if (s_state == PTP_SLAVE || (s_state == PTP_LISTENING && Sys_Due(now, s_t_listen)))
        become(PTP_MASTER, -1);
}

/* ------------------------------------------------------------------ servo */
static void servo(int64_t off)
{
    s_samples++;
    if (s_servo == 0 || (!s_have_delay && (off > 1000000 || off < -1000000)))
    {
        if (off > 20000 || off < -20000)                 /* coarse: step */
        {
            Eth_PtpStep(-off);
            s_steps++;
            s_have_ms = 0;
        }
        s_servo = 1;
        s_win_n = 0;
        return;
    }
    if (off > 2000000 || off < -2000000)                 /* > 2 ms: step after 8 in a row */
    {
        if (++s_big >= 8)
        {
            Eth_PtpStep(-off);
            s_steps++;
            s_big = 0;
            s_win_n = 0;
            s_have_ms = 0;
            s_locked = 0;
        }
        return;
    }
    s_big = 0;
    memmove(&s_win[1], &s_win[0], (WIN - 1) * sizeof(s_win[0]));
    s_win[0] = off;
    if (s_win_n < WIN) s_win_n++;
    int64_t v[WIN];
    int n = s_win_n;
    memcpy(v, s_win, sizeof(v));
    for (int i = 1; i < n; i++) for (int j = i; j > 0 && v[j] < v[j - 1]; j--) { int64_t t = v[j]; v[j] = v[j - 1]; v[j - 1] = t; }
    int64_t med = v[n / 2];
    s_off_f = (int32_t)med;

    double T = s_log_sync >= 0 ? (double)(1 << s_log_sync) : 1.0 / (double)(1 << -s_log_sync);
    if (T < 0.0625) T = 0.0625;
    const double kp = 0.25, ki = 0.016;                  /* time constant ~4 s */
    s_integral -= ki * (double)med * T;
    if (s_integral > 400000.0) s_integral = 400000.0;
    if (s_integral < -400000.0) s_integral = -400000.0;
    double f = s_integral - kp * (double)med;
    Eth_PtpAdjFreq((int32_t)f);

    int64_t am = med < 0 ? -med : med;
    if (am < 200000) { if (s_good < 255) s_good++; } else if (am > 1000000) s_good = 0;
    s_locked = s_good >= 16;
}

static void sample(int64_t t1, int64_t t2)
{
    s_ms_diff = t2 - t1;
    s_have_ms = 1;
    servo(s_ms_diff - (s_have_delay ? s_delay : 0));
}

/* ------------------------------------------------------------------ transmit */
static void send_announce(void)
{
    uint8_t *b = msg_begin(0);
    if (!b) return;
    hdr(b, M_ANNOUNCE, 64, 0x000C, s_seq_ann++, 5, LOG_ANNOUNCE);
    eth_ts_t t;
    Eth_PtpNow(&t);
    memset(b + 34, 0, 30);
    wr_ts(b + 34, ts_ns(&t));
    wr16(b + 44, 37);
    b[47] = s_p1; b[48] = s_cls; b[49] = s_acc; wr16(b + 50, s_var); b[52] = s_p2;
    memcpy(b + 53, s_clk, 8);
    wr16(b + 61, 0);
    b[63] = 0xA0;
    Net_UdpSend(64, 0);
}

static void send_sync(void)
{
    uint8_t *b = msg_begin(1);
    if (!b) return;
    uint16_t seq = s_seq_sync++;
    hdr(b, M_SYNC, 44, 0x0200, seq, 0, LOG_SYNC);
    eth_ts_t t;
    Eth_PtpNow(&t);
    wr_ts(b + 34, ts_ns(&t));
    Net_UdpSend(44, TAG(M_SYNC, seq));
}

static void send_followup(uint16_t seq, int64_t t1)
{
    uint8_t *b = msg_begin(0);
    if (!b) return;
    hdr(b, M_FUP, 44, 0, seq, 2, LOG_SYNC);
    wr_ts(b + 34, t1);
    Net_UdpSend(44, 0);
}

static void send_delay_req(void)
{
    uint8_t *b = msg_begin(1);
    if (!b) return;
    uint16_t seq = s_seq_dreq++;
    hdr(b, M_DREQ, 44, 0, seq, 1, 0x7F);
    memset(b + 34, 0, 10);
    s_dreq_seq_sent = seq;
    s_dreq_out = 1;
    s_have_t3 = 0;
    Net_UdpSend(44, TAG(M_DREQ, seq));
}

void Ptp_TxTimestamp(uint32_t tag, const eth_ts_t *ts)
{
    if ((tag & 0xFF000000u) != 0x50000000u) return;
    uint8_t type = (uint8_t)(tag >> 16);
    uint16_t seq = (uint16_t)tag;
    if (type == M_SYNC && s_state == PTP_MASTER) send_followup(seq, ts_ns(ts));
    else if (type == M_DREQ && s_dreq_out && seq == s_dreq_seq_sent) { s_t3 = ts_ns(ts); s_have_t3 = 1; }
}

/* ------------------------------------------------------------------ receive */
static int from_parent(const uint8_t *b)
{
    return s_state == PTP_SLAVE && s_parent >= 0 && memcmp(b + 20, s_fm[s_parent].port, 10) == 0;
}

static void rx(const udp_info_t *u, const uint8_t *b, uint32_t len)
{
    if (len < 34 || (b[1] & 15) != 2 || b[4] != s_domain || s_state == PTP_INIT) return;
    if (!memcmp(b + 20, s_clk, 8)) return;                     /* our own */
    uint8_t type = b[0] & 15;
    uint16_t seq = rd16(b + 30);
    uint32_t now = Sys_Ms();
    switch (type)
    {
    case M_ANNOUNCE:
    {
        if (len < 64) return;
        int k = -1, fr = -1;
        for (int i = 0; i < 4; i++)
        {
            if (s_fm[i].used && !memcmp(s_fm[i].port, b + 20, 10)) k = i;
            if ((!s_fm[i].used || !fm_valid(&s_fm[i], now)) && fr < 0 && i != s_parent) fr = i;
        }
        if (k < 0) { if (fr < 0) return; k = fr; memset(&s_fm[k], 0, sizeof(fm_t)); memcpy(s_fm[k].port, b + 20, 10); s_fm[k].used = 1; }
        fm_t *f = &s_fm[k];
        f->p1 = b[47]; f->cls = b[48]; f->acc = b[49]; f->var = rd16(b + 50); f->p2 = b[52];
        memcpy(f->gm, b + 53, 8);
        f->steps = rd16(b + 61);
        f->log_ann = (int8_t)b[33];
        f->ip = u->src_ip;
        f->t_last = now;
        f->count++;
        if (k == s_parent) set_gm(f->gm);
        bmca(now);
        break;
    }
    case M_SYNC:
        if (!from_parent(b) || len < 44) return;
        s_log_sync = (int8_t)b[33];
        if (rd16(b + 6) & 0x0200) { s_pend = 1; s_pend_seq = seq; s_pend_t2 = ts_ns(u->ts); s_pend_corr = rd_corr(b); }
        else sample(rd_ts(b + 34) + rd_corr(b), ts_ns(u->ts));
        break;
    case M_FUP:
        if (!from_parent(b) || len < 44 || !s_pend || seq != s_pend_seq) return;
        s_pend = 0;
        sample(rd_ts(b + 34) + s_pend_corr + rd_corr(b), s_pend_t2);
        break;
    case M_DRESP:
        if (!from_parent(b) || len < 54 || memcmp(b + 44, s_port, 10) || seq != s_dreq_seq_sent || !s_dreq_out) return;
        s_dreq_out = 0;
        s_log_dreq = (int8_t)b[33];
        if (!s_have_t3 || !s_have_ms) return;
        {
            int64_t t4 = rd_ts(b + 34) - rd_corr(b);
            int64_t d = (s_ms_diff + (t4 - s_t3)) / 2;
            if (d < 0) d = 0;
            if (d > 10000000) return;                          /* > 10 ms: nonsense */
            if (!s_have_delay) { s_delay = d; s_have_delay = 1; }
            else s_delay += (d - s_delay) / 8;
        }
        break;
    case M_DREQ:
        if (s_state != PTP_MASTER || len < 44) return;
        {
            uint8_t *o = msg_begin(0);
            if (!o) return;
            hdr(o, M_DRESP, 54, 0, seq, 3, 0);
            memcpy(o + 8, b + 8, 8);                           /* correction from the request */
            wr_ts(o + 34, ts_ns(u->ts));
            memcpy(o + 44, b + 20, 10);
            Net_UdpSend(54, 0);
        }
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ API */
void Ptp_Init(void)
{
    const uint8_t *m = g_net.mac;
    s_clk[0] = m[0]; s_clk[1] = m[1]; s_clk[2] = m[2]; s_clk[3] = 0xFF; s_clk[4] = 0xFE;
    s_clk[5] = m[3]; s_clk[6] = m[4]; s_clk[7] = m[5];
    memcpy(s_port, s_clk, 8);
    s_port[8] = 0; s_port[9] = 1;
    memcpy(s_gm, s_clk, 8);
    Eth_PtpSet(TAI_START, 0);
    Net_UdpBind(PORT_EVENT, rx);
    Net_UdpBind(PORT_GENERAL, rx);
    Net_Join(PTP_GROUP);
    s_state = PTP_INIT;
}

void Ptp_Poll(void)
{
    uint32_t now = Sys_Ms();
    if (!Net_Ready())
    {
        if (s_state != PTP_INIT) { become(PTP_INIT, -1); memset(s_fm, 0, sizeof(s_fm)); }
        return;
    }
    if (s_state == PTP_INIT) { s_state = PTP_LISTENING; s_t_listen = now + 6000; printf("PTP: listening\r\n"); }
    if (Sys_Due(now, s_t_bmca)) { s_t_bmca = now + 250; bmca(now); }
    if (s_state == PTP_MASTER)
    {
        if (Sys_Due(now, s_t_ann)) { s_t_ann += ANNOUNCE_MS; if (Sys_Due(now, s_t_ann)) s_t_ann = now + ANNOUNCE_MS; send_announce(); }
        if (Sys_Due(now, s_t_sync)) { s_t_sync += SYNC_MS; if (Sys_Due(now, s_t_sync)) s_t_sync = now + SYNC_MS; send_sync(); }
    }
    else if (s_state == PTP_SLAVE && s_have_ms && Sys_Due(now, s_t_dreq))
    {
        int8_t l = s_log_dreq;
        if (l < -3) l = -3;
        if (l > 4) l = 4;
        uint32_t iv = l >= 0 ? 1000u << l : 1000u >> -l;
        s_t_dreq = now + iv / 2 + (Sys_Ticks() * 7919u) % iv;   /* randomised around the interval */
        send_delay_req();
    }
}

int Ptp_State(void) { return s_state; }
int32_t Ptp_FreqPpb(void) { return s_state == PTP_SLAVE ? (int32_t)s_integral : 0; }   /* settled servo frequency */
int Ptp_Locked(void) { return s_state == PTP_MASTER || (s_state == PTP_SLAVE && s_locked); }
int32_t Ptp_OffsetNs(void) { return s_off_f; }
int32_t Ptp_DelayNs(void) { return (int32_t)s_delay; }
uint32_t Ptp_StepCount(void) { return s_steps; }
void Ptp_GmId(uint8_t id[8]) { memcpy(id, s_gm, 8); }
uint32_t Ptp_GmSeq(void) { return s_gm_seq; }
uint8_t Ptp_Domain(void) { return s_domain; }
void Ptp_SetPriority1(uint8_t p1) { s_p1 = p1; }

void Ptp_PrintStatus(void)
{
    static const char *nm[] = { "init", "listening", "master", "slave" };
    eth_ts_t t;
    Eth_PtpNow(&t);
    printf("PTP %s%s gm %02X%02X%02X.%02X%02X.%02X%02X%02X, offset %ld ns, delay %ld ns, freq %ld ppb, steps %lu, samples %lu, time %lu.%09lu\r\n",
           nm[s_state], (s_state == PTP_SLAVE) ? (s_locked ? " (locked)" : " (unlocked)") : "",
           s_gm[0], s_gm[1], s_gm[2], s_gm[3], s_gm[4], s_gm[5], s_gm[6], s_gm[7],
           (long)s_off_f, (long)s_delay, (long)Eth_PtpFreq(), (unsigned long)s_steps, (unsigned long)s_samples,
           (unsigned long)t.sec, (unsigned long)t.ns);
}
