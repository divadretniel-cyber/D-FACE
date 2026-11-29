/*
 * mdns.c - mDNS responder (RFC 6762/6763) for RAVENNA session discovery:
 *   <host>.local                                   A    -> our address
 *   _rtsp._tcp.local                               PTR  -> "<session>._rtsp._tcp.local"
 *   _ravenna_session._sub._rtsp._tcp.local         PTR  -> "<session>._rtsp._tcp.local"
 *   _services._dns-sd._udp.local                   PTR  -> _rtsp._tcp.local
 *   <session>._rtsp._tcp.local                     SRV  -> port 554 on <host>.local, TXT
 * Controllers (FreeAES67, AES67 Link, ...) browse the subtype, then fetch the SDP with
 * RTSP DESCRIBE rtsp://<ip>:554/by-name/<session> (aes67.c).
 * Responses go to the multicast group (and directly back for legacy one-shot queries).
 * Announced at start / address change (3 x), goodbye (TTL 0) when the stream stops.
 */
#include <string.h>
#include <ctype.h>
#include "debug.h"
#include "mdns.h"
#include "net.h"
#include "aes67.h"
#include "systime.h"

#define MDNS_GROUP IP4(224, 0, 0, 251)
#define MDNS_PORT  5353
#define T_A   1
#define T_PTR 12
#define T_TXT 16
#define T_SRV 33
#define T_ANY 255

enum { R_A = 1, R_PTR_RTSP = 2, R_PTR_SUB = 4, R_PTR_SVC = 8, R_SRV = 16, R_TXT = 32, R_ALL = 63,
       R_PTR_NMOS = 64, R_SRV_NMOS = 128, R_TXT_NMOS = 256, R_PTR_SVC_NMOS = 512,
       R_NMOS = R_PTR_NMOS | R_SRV_NMOS | R_TXT_NMOS | R_PTR_SVC_NMOS };

static uint32_t s_t_ann, s_key_ip, s_key_sdp;
static uint8_t  s_ann_n, s_svc_on;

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

static const char *const N_RTSP[] = { "_rtsp", "_tcp", "local", 0 };
static const char *const N_SUB[]  = { "_ravenna_session", "_sub", "_rtsp", "_tcp", "local", 0 };
static const char *const N_SVC[]  = { "_services", "_dns-sd", "_udp", "local", 0 };
static const char *const N_NMOS[] = { "_nmos-node", "_tcp", "local", 0 };   /* NMOS IS-04 node (nmos.c, port 80) */

static uint8_t *rr(uint8_t *o, const char *const *name, uint16_t type, int flush, uint32_t ttl)
{
    o = put_name(o, name);
    wr16(o, type);
    wr16(o + 2, (uint16_t)(flush ? 0x8001 : 0x0001));
    wr32(o + 4, ttl);
    return o + 8;                               /* rdlength follows */
}

static uint32_t build(uint8_t *p, uint16_t id, uint32_t set, int goodbye)
{
    const char *inst[] = { Aes67_TxName(), "_rtsp", "_tcp", "local", 0 };
    const char *host[] = { g_net.host, "local", 0 };
    uint32_t ttl_h = goodbye ? 0 : 120, ttl_s = goodbye ? 0 : 4500;
    uint8_t *o = p + 12, *l;
    uint16_t an = 0;
    memset(p, 0, 12);
    wr16(p, id);
    wr16(p + 2, 0x8400);                        /* response, authoritative */
    if (set & R_PTR_RTSP) { o = rr(o, N_RTSP, T_PTR, 0, ttl_s); l = o; o = put_name(o + 2, inst); wr16(l, (uint16_t)(o - l - 2)); an++; }
    if (set & R_PTR_SUB)  { o = rr(o, N_SUB, T_PTR, 0, ttl_s);  l = o; o = put_name(o + 2, inst); wr16(l, (uint16_t)(o - l - 2)); an++; }
    if (set & R_PTR_SVC)  { o = rr(o, N_SVC, T_PTR, 0, ttl_s);  l = o; o = put_name(o + 2, N_RTSP); wr16(l, (uint16_t)(o - l - 2)); an++; }
    if (set & R_SRV)
    {
        o = rr(o, inst, T_SRV, 1, ttl_h);
        l = o;
        wr16(o + 2, 0); wr16(o + 4, 0); wr16(o + 6, 554);
        o = put_name(o + 8, host);
        wr16(l, (uint16_t)(o - l - 2));
        an++;
    }
    if (set & R_TXT) { o = rr(o, inst, T_TXT, 1, ttl_s); wr16(o, 1); o[2] = 0; o += 3; an++; }
    const char *ninst[] = { g_net.host, "_nmos-node", "_tcp", "local", 0 };
    if (set & R_PTR_NMOS) { o = rr(o, N_NMOS, T_PTR, 0, ttl_s); l = o; o = put_name(o + 2, ninst); wr16(l, (uint16_t)(o - l - 2)); an++; }
    if (set & R_PTR_SVC_NMOS) { o = rr(o, N_SVC, T_PTR, 0, ttl_s); l = o; o = put_name(o + 2, N_NMOS); wr16(l, (uint16_t)(o - l - 2)); an++; }
    if (set & R_SRV_NMOS)
    {
        o = rr(o, ninst, T_SRV, 1, ttl_h);
        l = o;
        wr16(o + 2, 0); wr16(o + 4, 0); wr16(o + 6, 80);
        o = put_name(o + 8, host);
        wr16(l, (uint16_t)(o - l - 2));
        an++;
    }
    if (set & R_TXT_NMOS)
    {
        static const char *const kv[] = { "api_proto=http", "api_ver=v1.3", "api_auth=false", "pri=100", 0 };
        o = rr(o, ninst, T_TXT, 1, ttl_s);
        l = o;
        o += 2;
        for (int k = 0; kv[k]; k++) o = put_label(o, kv[k]);
        wr16(l, (uint16_t)(o - l - 2));
        an++;
    }
    if (set & R_A) { o = rr(o, host, T_A, 1, ttl_h); wr16(o, 4); wr32(o + 2, g_net.ip); o += 6; an++; }
    wr16(p + 6, an);
    return (uint32_t)(o - p);
}

static void send_set(uint32_t dst, uint16_t dport, uint16_t id, uint32_t set, int goodbye)
{
    if (!g_net.ip) return;
    Net_UdpSetTtl(255);
    uint8_t *p = Net_UdpBegin(dst, dport, MDNS_PORT);
    if (!p) return;
    Net_UdpSend(build(p, id, set, goodbye), 0);
}

/* decode a (possibly compressed) name at off into lower-case "a.b.c"; returns the offset after it */
static int get_name(const uint8_t *m, uint32_t len, uint32_t off, char *out, uint32_t outsz)
{
    uint32_t o = 0, end = 0, jumps = 0;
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
        if (o && o < outsz - 1) out[o++] = '.';
        for (uint32_t i = 0; i < c && o < outsz - 1; i++) out[o++] = (char)tolower(m[off + 1 + i]);
        off += 1u + c;
    }
    out[o] = 0;
    return end ? (int)end : -1;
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

static void rx(const udp_info_t *u, const uint8_t *m, uint32_t len)
{
    if (len < 12 || (rd16(m + 2) & 0x8000) || !g_net.ip) return;      /* queries only */
    uint16_t qd = rd16(m + 4);
    uint32_t off = 12, set = 0;
    const char *inst[] = { Aes67_TxName(), "_rtsp", "_tcp", "local", 0 };
    const char *host[] = { g_net.host, "local", 0 };
    const char *ninst[] = { g_net.host, "_nmos-node", "_tcp", "local", 0 };
    for (uint16_t i = 0; i < qd; i++)
    {
        char q[96];
        int e = get_name(m, len, off, q, sizeof(q));
        if (e < 0 || (uint32_t)e + 4 > len) return;
        uint16_t type = rd16(m + e);
        off = (uint32_t)e + 4;
        int any = type == T_ANY;
        if (name_eq(q, host) && (any || type == T_A)) set |= R_A;
        if (name_eq(q, N_NMOS) && (any || type == T_PTR)) set |= R_PTR_NMOS | R_SRV_NMOS | R_TXT_NMOS | R_A;
        if (name_eq(q, N_SVC) && (any || type == T_PTR)) set |= R_PTR_SVC_NMOS;
        if (name_eq(q, ninst) && (any || type == T_SRV)) set |= R_SRV_NMOS | R_A;
        if (name_eq(q, ninst) && (any || type == T_TXT)) set |= R_TXT_NMOS;
        if (!s_svc_on) continue;
        if (name_eq(q, N_SUB) && (any || type == T_PTR)) set |= R_PTR_SUB | R_SRV | R_TXT | R_A;
        if (name_eq(q, N_RTSP) && (any || type == T_PTR)) set |= R_PTR_RTSP | R_SRV | R_TXT | R_A;
        if (name_eq(q, N_SVC) && (any || type == T_PTR)) set |= R_PTR_SVC;
        if (name_eq(q, inst) && (any || type == T_SRV)) set |= R_SRV | R_A;
        if (name_eq(q, inst) && (any || type == T_TXT)) set |= R_TXT;
    }
    if (!set) return;
    if (u->src_port != MDNS_PORT) send_set(u->src_ip, u->src_port, rd16(m), set, 0);   /* legacy unicast */
    else send_set(MDNS_GROUP, MDNS_PORT, 0, set, 0);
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
        if (s_svc_on && !svc) send_set(MDNS_GROUP, MDNS_PORT, 0, R_ALL & ~R_A, 1);   /* goodbye */
        s_key_ip = g_net.ip;
        s_svc_on = (uint8_t)svc;
        s_key_sdp = Aes67_TxSdpSeq();
        s_ann_n = 0;
        s_t_ann = now;
    }
    if (s_ann_n < 3 && Sys_Due(now, s_t_ann))
    {
        send_set(MDNS_GROUP, MDNS_PORT, 0, (s_svc_on ? R_ALL : R_A) | R_NMOS, 0);
        s_ann_n++;
        s_t_ann = now + 1000u * s_ann_n;
    }
}
