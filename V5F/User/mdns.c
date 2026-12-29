/*
 * mdns.c - mDNS responder (RFC 6762/6763) for RAVENNA / AES67 discovery and NMOS:
 *   <host>.local                                   A    -> our address
 * our stream (while it is sent):
 *   _rtsp._tcp.local                               PTR  -> "<session>._rtsp._tcp.local"
 *   _ravenna_session._sub._rtsp._tcp.local         PTR  -> "<session>._rtsp._tcp.local"
 *   <session>._rtsp._tcp.local                     SRV  -> port 554 on <host>.local, TXT (empty)
 * the device (always; RAVENNA device record, as Merging devices publish it):
 *   _rtsp._tcp.local, _ravenna._sub._rtsp._tcp.local   PTR -> "<host>._rtsp._tcp.local" (SRV 554)
 *   _http._tcp.local, _ravenna._sub._http._tcp.local   PTR -> "<host>._http._tcp.local" (SRV 80,
 *                                                  TXT vendor / product / version as "key:value",
 *                                                  the way Merging writes it; the HTTP server
 *                                                  is nmos.c, which also answers RTSP on port 80)
 *   _nmos-node._tcp.local                          PTR  -> "<host>._nmos-node._tcp.local" (SRV 80)
 *   _services._dns-sd._udp.local                   PTR  -> _rtsp._tcp, _http._tcp, _nmos-node._tcp
 * Controllers (FreeAES67, ANEMAN, Merging devices, ...) browse the subtypes, then fetch the SDP with
 * RTSP DESCRIBE rtsp://<ip>:554/by-name/<session> (aes67.c).
 * Announced 3 x at start / address change / new SDP, then every 60 s (a Merging Anubis does not
 * query once it has booted, it relies on announcements). Goodbye (TTL 0) for the stream records
 * when the stream stops. Answers go to the multicast group; legacy one-shot queries (source port
 * != 5353) get a unicast answer with the question repeated, no cache-flush bit and TTL <= 10 s
 * (RFC 6762 6.7). Answers that do not fit in one packet are split.
 * Browser (RAVENNA sources, ravc.c): PTR query for _ravenna_session._sub._rtsp._tcp 1 s, 3 s and 9 s
 * after the address is set, then every 2 min; every response we hear (also answers to other
 * devices' queries) feeds PTR / SRV / A records to ravc.c; a session without SRV gets an SRV query.
 */
#include <string.h>
#include <ctype.h>
#include "debug.h"
#include "mdns.h"
#include "net.h"
#include "aes67.h"
#include "systime.h"
#include "ravc.h"
#include "../../V3F/User/version.h"

#define MDNS_GROUP IP4(224, 0, 0, 251)
#define MDNS_PORT  5353
#define REANNOUNCE_MS 60000u
#define PKT_LIMIT  1100u                        /* start a new packet when the answer passes this */
#define T_A   1
#define T_PTR 12
#define T_TXT 16
#define T_SRV 33
#define T_ANY 255

enum
{
    R_A        = 1u << 0,
    /* our stream (session) */
    R_S_PTR    = 1u << 1,  R_S_SUB  = 1u << 2,  R_S_SRV  = 1u << 3,  R_S_TXT  = 1u << 4,
    /* RAVENNA device: RTSP and HTTP */
    R_D_PTR    = 1u << 5,  R_D_SUB  = 1u << 6,  R_D_SRV  = 1u << 7,  R_D_TXT  = 1u << 8,
    R_H_PTR    = 1u << 9,  R_H_SUB  = 1u << 10, R_H_SRV  = 1u << 11, R_H_TXT  = 1u << 12,
    /* NMOS node */
    R_N_PTR    = 1u << 13, R_N_SRV  = 1u << 14, R_N_TXT  = 1u << 15,
    /* service type enumeration */
    R_SVC_RTSP = 1u << 16, R_SVC_HTTP = 1u << 17, R_SVC_NMOS = 1u << 18,
    R_NBITS    = 19,

    R_SESS = R_S_PTR | R_S_SUB | R_S_SRV | R_S_TXT,
    R_DEV  = R_D_PTR | R_D_SUB | R_D_SRV | R_D_TXT | R_H_PTR | R_H_SUB | R_H_SRV | R_H_TXT | R_SVC_RTSP | R_SVC_HTTP,
    R_NMOS = R_N_PTR | R_N_SRV | R_N_TXT | R_SVC_NMOS,
};

static uint32_t s_t_ann, s_key_ip, s_key_sdp, s_t_browse, s_t_resolve;
static uint8_t  s_ann_n, s_svc_on, s_browse_n;

static inline void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static inline void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static inline uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }

/* a name = list of labels; the session label may contain spaces/dots, so labels are explicit */
static uint8_t *put_label(uint8_t *o, const char *l)
{
    uint32_t n = (uint32_t)strlen(l);
    if (n > 63) n = 63;
    *o++ = (uint8_t)n;
    memcpy(o, l, n);
    return o + n;
}
static uint8_t *put_name(uint8_t *o, const char *const *labels)
{
    for (; *labels; labels++) o = put_label(o, *labels);
    *o++ = 0;
    return o;
}

static const char *const N_RTSP[]     = { "_rtsp", "_tcp", "local", 0 };
static const char *const N_SUB[]      = { "_ravenna_session", "_sub", "_rtsp", "_tcp", "local", 0 };
static const char *const N_RAV_RTSP[] = { "_ravenna", "_sub", "_rtsp", "_tcp", "local", 0 };
static const char *const N_HTTP[]     = { "_http", "_tcp", "local", 0 };
static const char *const N_RAV_HTTP[] = { "_ravenna", "_sub", "_http", "_tcp", "local", 0 };
static const char *const N_SVC[]      = { "_services", "_dns-sd", "_udp", "local", 0 };
static const char *const N_NMOS[]     = { "_nmos-node", "_tcp", "local", 0 };   /* NMOS IS-04 node (nmos.c, port 80) */

/* names with our host / session label (rebuilt per use: the host and stream name are fixed at
 * boot, but keep it simple and safe) */
typedef struct
{
    const char *host[3], *sess[5], *dev_rtsp[5], *dev_http[5], *nmos[5];
} names_t;
static void names(names_t *n)
{
    const char *h = g_net.host, *s = Aes67_TxName();
    const char *const host[3] = { h, "local", 0 };
    const char *const sess[5] = { s, "_rtsp", "_tcp", "local", 0 };
    const char *const dr[5]   = { h, "_rtsp", "_tcp", "local", 0 };
    const char *const dh[5]   = { h, "_http", "_tcp", "local", 0 };
    const char *const nm[5]   = { h, "_nmos-node", "_tcp", "local", 0 };
    memcpy(n->host, host, sizeof(host)); memcpy(n->sess, sess, sizeof(sess));
    memcpy(n->dev_rtsp, dr, sizeof(dr)); memcpy(n->dev_http, dh, sizeof(dh)); memcpy(n->nmos, nm, sizeof(nm));
}

/* one packet being built */
typedef struct
{
    uint32_t dst;
    uint16_t dport, id;
    uint8_t  legacy, goodbye;
    const uint8_t *q;                           /* legacy: question section to repeat */
    uint16_t qlen, qd;
    uint8_t *p, *o;                             /* packet start, write position */
    uint16_t an;
} pkt_t;

static int pkt_begin(pkt_t *k)
{
    Net_UdpSetTtl(255);
    k->p = Net_UdpBegin(k->dst, k->dport, MDNS_PORT);
    if (!k->p) return 0;
    memset(k->p, 0, 12);
    wr16(k->p, k->legacy ? k->id : 0);
    wr16(k->p + 2, 0x8400);                     /* response, authoritative */
    k->o = k->p + 12;
    if (k->legacy && k->qd)
    {
        memcpy(k->o, k->q, k->qlen);
        k->o += k->qlen;
        wr16(k->p + 4, k->qd);
    }
    k->an = 0;
    return 1;
}

static void pkt_send(pkt_t *k)
{
    if (!k->p) return;
    wr16(k->p + 6, k->an);
    Net_UdpSend((uint32_t)(k->o - k->p), 0);
    k->p = 0;
}

/* record header: name, type, class (cache-flush for unique records, never in legacy answers), TTL */
static uint8_t *rr(pkt_t *k, const char *const *name, uint16_t type, int unique, uint32_t ttl)
{
    uint8_t *o = put_name(k->o, name);
    if (k->goodbye) ttl = 0;
    else if (k->legacy && ttl > 10u) ttl = 10u;
    wr16(o, type);
    wr16(o + 2, (uint16_t)((unique && !k->legacy) ? 0x8001 : 0x0001));
    wr32(o + 4, ttl);
    return o + 8;                               /* rdlength follows */
}

static void rec_ptr(pkt_t *k, const char *const *name, const char *const *target)
{
    uint8_t *l = rr(k, name, T_PTR, 0, 4500);
    k->o = put_name(l + 2, target);
    wr16(l, (uint16_t)(k->o - l - 2));
}

static void rec_srv(pkt_t *k, const char *const *name, uint16_t port, const char *const *host)
{
    uint8_t *l = rr(k, name, T_SRV, 1, 120);
    wr16(l + 2, 0); wr16(l + 4, 0); wr16(l + 6, port);
    k->o = put_name(l + 8, host);
    wr16(l, (uint16_t)(k->o - l - 2));
}

static void rec_txt(pkt_t *k, const char *const *name, const char *const *kv)
{
    uint8_t *l = rr(k, name, T_TXT, 1, 4500);
    uint8_t *o = l + 2;
    if (!kv || !kv[0]) *o++ = 0;                /* empty TXT = one empty string (RFC 6763 6.1) */
    else for (; *kv; kv++) o = put_label(o, *kv);
    wr16(l, (uint16_t)(o - l - 2));
    k->o = o;
}

static void emit(pkt_t *k, uint32_t bit, const names_t *n)
{
    static const char *const kv_nmos[] = { "api_proto=http", "api_ver=v1.3", "api_auth=false", "pri=100", 0 };
    static const char *const kv_http[] = { "vendor:D-FACE", "product:D-FACE", "version:" AIF_VERSION, 0 };
    switch (bit)
    {
    case R_A:
    {
        uint8_t *l = rr(k, n->host, T_A, 1, 120);
        wr16(l, 4); wr32(l + 2, g_net.ip);
        k->o = l + 6;
        break;
    }
    case R_S_PTR:    rec_ptr(k, N_RTSP, n->sess); break;
    case R_S_SUB:    rec_ptr(k, N_SUB, n->sess); break;
    case R_S_SRV:    rec_srv(k, n->sess, 554, n->host); break;
    case R_S_TXT:    rec_txt(k, n->sess, 0); break;
    case R_D_PTR:    rec_ptr(k, N_RTSP, n->dev_rtsp); break;
    case R_D_SUB:    rec_ptr(k, N_RAV_RTSP, n->dev_rtsp); break;
    case R_D_SRV:    rec_srv(k, n->dev_rtsp, 554, n->host); break;
    case R_D_TXT:    rec_txt(k, n->dev_rtsp, 0); break;
    case R_H_PTR:    rec_ptr(k, N_HTTP, n->dev_http); break;
    case R_H_SUB:    rec_ptr(k, N_RAV_HTTP, n->dev_http); break;
    case R_H_SRV:    rec_srv(k, n->dev_http, 80, n->host); break;
    case R_H_TXT:    rec_txt(k, n->dev_http, kv_http); break;
    case R_N_PTR:    rec_ptr(k, N_NMOS, n->nmos); break;
    case R_N_SRV:    rec_srv(k, n->nmos, 80, n->host); break;
    case R_N_TXT:    rec_txt(k, n->nmos, kv_nmos); break;
    case R_SVC_RTSP: rec_ptr(k, N_SVC, N_RTSP); break;
    case R_SVC_HTTP: rec_ptr(k, N_SVC, N_HTTP); break;
    case R_SVC_NMOS: rec_ptr(k, N_SVC, N_NMOS); break;
    default: return;
    }
    k->an++;
}

static void send_set(pkt_t *k, uint32_t set)
{
    if (!g_net.ip || !set) return;
    names_t n;
    names(&n);
    k->p = 0;
    for (uint32_t b = 0; b < R_NBITS; b++)
    {
        uint32_t bit = 1u << b;
        if (!(set & bit)) continue;
        if (k->p && (uint32_t)(k->o - k->p) > PKT_LIMIT) pkt_send(k);
        if (!k->p && !pkt_begin(k)) return;     /* no TX buffer / no ARP entry yet */
        emit(k, bit, &n);
    }
    pkt_send(k);
}

static void announce(uint32_t set, int goodbye)
{
    pkt_t k;
    memset(&k, 0, sizeof(k));
    k.dst = MDNS_GROUP; k.dport = MDNS_PORT; k.goodbye = (uint8_t)goodbye;
    send_set(&k, set);
}

/* decode a (possibly compressed) name at off into lower-case "a.b.c"; returns the offset after it.
 * first != 0: the first label goes there as it is (case kept, may contain dots), out = the rest */
static int get_name2(const uint8_t *m, uint32_t len, uint32_t off, char *first, uint32_t firstsz, char *out, uint32_t outsz)
{
    uint32_t o = 0, end = 0, jumps = 0, nl = 0;
    while (off < len)
    {
        uint8_t c = m[off];
        if (c == 0) { if (!end) end = off + 1; break; }
        if ((c & 0xC0) == 0xC0)
        {
            if (off + 1 >= len || ++jumps > 8) return -1;
            if (!end) end = off + 2;
            off = (uint32_t)((c & 0x3F) << 8 | m[off + 1]);
            continue;
        }
        if (off + 1 + c > len) return -1;
        if (first && nl++ == 0)
        {
            uint32_t n = c < firstsz - 1 ? c : firstsz - 1;
            memcpy(first, m + off + 1, n);
            first[n] = 0;
            off += 1u + c;
            continue;
        }
        if (o && o < outsz - 1) out[o++] = '.';
        for (uint32_t i = 0; i < c && o < outsz - 1; i++) out[o++] = (char)tolower(m[off + 1 + i]);
        off += 1u + c;
    }
    out[o] = 0;
    if (first && !nl) first[0] = 0;
    return end ? (int)end : -1;
}
static int get_name(const uint8_t *m, uint32_t len, uint32_t off, char *out, uint32_t outsz)
{
    return get_name2(m, len, off, 0, 0, out, outsz);
}

static int name_eq(const char *q, const char *const *labels)
{
    char b[96];
    uint32_t o = 0;
    for (; *labels; labels++)
    {
        if (o) b[o++] = '.';
        for (const char *s = *labels; *s && o < sizeof(b) - 2; s++) b[o++] = (char)tolower(*s);
    }
    b[o] = 0;
    return !strcmp(q, b);
}

static inline uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* responses (any, also to other devices' queries): RAVENNA session PTR -> SRV -> A, in three
 * passes so the order of the records in the packet does not matter */
static void resp_rx(const udp_info_t *u, const uint8_t *m, uint32_t len)
{
    uint32_t off = 12, nrr = (uint32_t)rd16(m + 6) + rd16(m + 8) + rd16(m + 10);
    char q[96];
    for (uint16_t i = rd16(m + 4); i; i--)
    {
        int e = get_name(m, len, off, q, sizeof(q));
        if (e < 0 || (uint32_t)e + 4 > len) return;
        off = (uint32_t)e + 4;
    }
    if (nrr > 64) nrr = 64;
    for (int pass = 0; pass < 3; pass++)
    {
        uint32_t o = off;
        for (uint32_t i = 0; i < nrr; i++)
        {
            char inst[64], rest[64];
            int e = pass == 1 ? get_name2(m, len, o, inst, sizeof(inst), rest, sizeof(rest)) : get_name(m, len, o, q, sizeof(q));
            if (e < 0 || (uint32_t)e + 10 > len) return;
            uint16_t type = rd16(m + e), rdl = rd16(m + e + 8);
            uint32_t ttl = rd32(m + e + 4), rd = (uint32_t)e + 10;
            if (rd + rdl > len) return;
            o = rd + rdl;
            if (pass == 0 && type == T_PTR && name_eq(q, N_SUB))
            {
                if (get_name2(m, len, rd, inst, sizeof(inst), rest, sizeof(rest)) > 0 && !strcmp(rest, "_rtsp._tcp.local") && inst[0])
                    Ravc_Ptr(inst, ttl, u->src_ip);
            }
            else if (pass == 1 && type == T_SRV && rdl > 6 && !strcmp(rest, "_rtsp._tcp.local") && inst[0])
            {
                char host[64];
                if (get_name(m, len, rd + 6, host, sizeof(host)) > 0) Ravc_Srv(inst, rd16(m + rd + 4), host, ttl, u->src_ip);
            }
            else if (pass == 2 && type == T_A && rdl == 4 && ttl) Ravc_A(q, rd32(m + rd));
        }
    }
}

/* one question (QM) to the group, from port 5353 */
static void query(const char *const *name, uint16_t type)
{
    if (!g_net.ip) return;
    Net_UdpSetTtl(255);
    uint8_t *p = Net_UdpBegin(MDNS_GROUP, MDNS_PORT, MDNS_PORT);
    if (!p) return;
    memset(p, 0, 12);
    wr16(p + 4, 1);
    uint8_t *o = put_name(p + 12, name);
    wr16(o, type); wr16(o + 2, 1);
    Net_UdpSend((uint32_t)(o + 4 - p), 0);
}

static void rx(const udp_info_t *u, const uint8_t *m, uint32_t len)
{
    if (len < 12 || !g_net.ip) return;
    if (rd16(m + 2) & 0x8000) { if (u->src_ip != g_net.ip) resp_rx(u, m, len); return; }
    uint16_t qd = rd16(m + 4);
    uint32_t off = 12, set = 0;
    names_t n;
    names(&n);
    for (uint16_t i = 0; i < qd; i++)
    {
        char q[96];
        int e = get_name(m, len, off, q, sizeof(q));
        if (e < 0 || (uint32_t)e + 4 > len) return;
        uint16_t type = rd16(m + e);
        off = (uint32_t)e + 4;
        int any = type == T_ANY, ptr = any || type == T_PTR, srv = any || type == T_SRV, txt = any || type == T_TXT;
        if (name_eq(q, n.host) && (any || type == T_A)) set |= R_A;
        /* device + NMOS (always) */
        if (ptr && name_eq(q, N_SVC)) set |= R_SVC_RTSP | R_SVC_HTTP | R_SVC_NMOS;
        if (ptr && name_eq(q, N_RTSP)) set |= R_D_PTR | R_D_SRV | R_D_TXT | R_A;
        if (ptr && name_eq(q, N_RAV_RTSP)) set |= R_D_SUB | R_D_SRV | R_D_TXT | R_A;
        if (ptr && name_eq(q, N_HTTP)) set |= R_H_PTR | R_H_SRV | R_H_TXT | R_A;
        if (ptr && name_eq(q, N_RAV_HTTP)) set |= R_H_SUB | R_H_SRV | R_H_TXT | R_A;
        if (ptr && name_eq(q, N_NMOS)) set |= R_N_PTR | R_N_SRV | R_N_TXT | R_A;
        if (name_eq(q, n.dev_rtsp)) set |= (srv ? R_D_SRV | R_A : 0) | (txt ? R_D_TXT : 0);
        if (name_eq(q, n.dev_http)) set |= (srv ? R_H_SRV | R_A : 0) | (txt ? R_H_TXT : 0);
        if (name_eq(q, n.nmos)) set |= (srv ? R_N_SRV | R_A : 0) | (txt ? R_N_TXT : 0);
        /* our stream (only while it is sent) */
        if (!s_svc_on) continue;
        if (ptr && name_eq(q, N_SUB)) set |= R_S_SUB | R_S_SRV | R_S_TXT | R_A;
        if (ptr && name_eq(q, N_RTSP)) set |= R_S_PTR | R_S_SRV | R_S_TXT | R_A;
        if (name_eq(q, n.sess)) set |= (srv ? R_S_SRV | R_A : 0) | (txt ? R_S_TXT : 0);
    }
    if (!set) return;
    pkt_t k;
    memset(&k, 0, sizeof(k));
    if (u->src_port != MDNS_PORT)                /* legacy unicast: answer directly, repeat the question */
    {
        k.dst = u->src_ip; k.dport = u->src_port; k.id = rd16(m); k.legacy = 1;
        if (off - 12u <= 300u) { k.q = m + 12; k.qlen = (uint16_t)(off - 12u); k.qd = qd; }
    }
    else { k.dst = MDNS_GROUP; k.dport = MDNS_PORT; }
    send_set(&k, set);
}

void Mdns_Init(void)
{
    Net_UdpBind(MDNS_PORT, rx);
    Net_Join(MDNS_GROUP);
}

void Mdns_Poll(void)
{
    uint32_t now = Sys_Ms();
    if (!Net_Ready()) { s_key_ip = 0; s_svc_on = 0; return; }
    int svc = Aes67_TxOn();
    if (g_net.ip != s_key_ip || svc != s_svc_on || (svc && Aes67_TxSdpSeq() != s_key_sdp))
    {
        if (s_svc_on && !svc) announce(R_SESS, 1);   /* goodbye for the stream */
        s_key_ip = g_net.ip;
        s_svc_on = (uint8_t)svc;
        s_key_sdp = Aes67_TxSdpSeq();
        s_ann_n = 0;
        s_t_ann = now;
        s_browse_n = 0;
        s_t_browse = now + 1000u;
    }
    if (Sys_Due(now, s_t_browse))                   /* RAVENNA sources: 1 s, 3 s, 9 s, then every 2 min */
    {
        query(N_SUB, T_PTR);
        s_browse_n++;
        s_t_browse = now + (s_browse_n == 1 ? 2000u : s_browse_n == 2 ? 6000u : 120000u);
    }
    if (Sys_Due(now, s_t_resolve))                  /* a session announced without its SRV */
    {
        s_t_resolve = now + 500u;
        const char *inst = Ravc_Unresolved();
        if (inst)
        {
            const char *n[] = { inst, "_rtsp", "_tcp", "local", 0 };
            query(n, T_SRV);
        }
    }
    if (Sys_Due(now, s_t_ann))
    {
        announce(R_A | R_DEV | R_NMOS | (s_svc_on ? R_SESS : 0), 0);
        if (s_ann_n < 3) s_ann_n++;
        s_t_ann = now + (s_ann_n < 3 ? 1000u * s_ann_n : REANNOUNCE_MS);
    }
}
