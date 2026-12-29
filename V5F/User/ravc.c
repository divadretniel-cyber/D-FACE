/*
 * ravc.c - RAVENNA source client (see ravc.h).
 * mdns.c hands in PTR (_ravenna_session._sub._rtsp._tcp -> instance), SRV (instance -> host, port)
 * and A (host -> address) records. Each resolved session is described with one RTSP DESCRIBE
 * (one TCP connection at a time, 4 s timeout), again every 2 min (the SDP can change) and after a
 * new SRV / address. Failures back off 5 s .. 60 s. A goodbye (PTR TTL 0) or the PTR TTL running
 * out removes the session from aes67.c. Merging devices serve RTSP on port 80 (SRV says so) and
 * session names may contain '/' (sent as %2F).
 */
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <ctype.h>
#include "debug.h"
#include "ravc.h"
#include "net.h"
#include "aes67.h"
#include "systime.h"

#define RAV_N       16
#define REFRESH_MS  120000u
#define JOB_MS      4000u
#define TTL_MAX     4500u

typedef struct
{
    uint8_t  used, srv, ok, fails;
    uint8_t  logged;                        /* failure already logged (log each problem once) */
    char     name[64];                      /* instance label = session name, as announced */
    char     host[48];                      /* SRV target, lower case */
    uint32_t ip;                            /* A record of host (or the announcing address) */
    uint16_t port;
    uint32_t expire, t_next, t_ask;
} rav_t;

static rav_t    s_rav[RAV_N];
static int      s_job = -1, s_job_i = -1, s_job_res;   /* TCP handle, table index, 1 ok / -1 failed / -2 SDP not playable / 0 open */
static uint32_t s_job_t, s_cseq;
static char     s_req[400];
static uint8_t  s_log;
static uint32_t s_n_ok, s_n_fail;

void Ravc_Log(int on) { s_log = (uint8_t)(on != 0); }

static rav_t *find(const char *inst)
{
    for (int i = 0; i < RAV_N; i++) if (s_rav[i].used && !strcasecmp(s_rav[i].name, inst)) return &s_rav[i];
    return 0;
}

static void drop(rav_t *r, const char *why)
{
    if (s_job >= 0 && s_job_i == (int)(r - s_rav)) { Net_TcpAbort(s_job); s_job = -1; s_job_i = -1; }
    if (r->ok) Aes67_RavGone(r->ip, r->name);
    printf("RAV: '%s' gone (%s)\r\n", r->name, why);
    r->used = 0;
}

void Ravc_Ptr(const char *inst, uint32_t ttl, uint32_t src_ip)
{
    if (src_ip == g_net.ip) return;                 /* our own stream */
    rav_t *r = find(inst);
    if (!ttl) { if (r) drop(r, "goodbye"); return; }
    uint32_t now = Sys_Ms();
    if (!r)
    {
        for (int i = 0; i < RAV_N && !r; i++) if (!s_rav[i].used) r = &s_rav[i];
        if (!r) return;                             /* table full */
        memset(r, 0, sizeof(*r));
        strncpy(r->name, inst, sizeof(r->name) - 1);
        r->used = 1;
        r->ip = src_ip;
        r->t_next = now;
        r->t_ask = now + 1000u;                     /* SRV usually comes in the same packet */
        if (s_log) printf("RAV: found '%s' (from %s)\r\n", inst, Net_IpStr(src_ip));
    }
    r->expire = now + (ttl > TTL_MAX ? TTL_MAX : ttl) * 1000u;
}

void Ravc_Srv(const char *inst, uint16_t port, const char *host, uint32_t ttl, uint32_t src_ip)
{
    (void)src_ip;
    rav_t *r = find(inst);
    if (!r) return;
    if (!ttl) { r->srv = 0; return; }
    if (r->srv && port == r->port && !strcmp(host, r->host)) return;
    r->port = port;
    strncpy(r->host, host, sizeof(r->host) - 1);
    r->host[sizeof(r->host) - 1] = 0;
    r->srv = 1;
    r->fails = 0;
    r->t_next = Sys_Ms();
    if (s_log) printf("RAV: '%s' -> %s port %u\r\n", r->name, r->host, port);
}

void Ravc_A(const char *host, uint32_t ip)
{
    if (!ip) return;
    for (int i = 0; i < RAV_N; i++)
    {
        rav_t *r = &s_rav[i];
        if (!r->used || !r->srv || r->ip == ip || strcmp(r->host, host)) continue;
        if (r->ok) { Aes67_RavGone(r->ip, r->name); r->ok = 0; }
        r->ip = ip;
        r->t_next = Sys_Ms();
    }
}

const char *Ravc_Unresolved(void)
{
    uint32_t now = Sys_Ms();
    for (int i = 0; i < RAV_N; i++)
    {
        rav_t *r = &s_rav[i];
        if (r->used && !r->srv && Sys_Due(now, r->t_ask)) { r->t_ask = now + 2000u; return r->name; }
    }
    return 0;
}

/* ---- RTSP DESCRIBE ---- */
static uint32_t url_enc(char *o, uint32_t n, const char *s)
{
    static const char hx[] = "0123456789ABCDEF";
    uint32_t k = 0;
    for (; *s && k + 4 < n; s++)
    {
        unsigned char c = (unsigned char)*s;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o[k++] = (char)c;
        else { o[k++] = '%'; o[k++] = hx[c >> 4]; o[k++] = hx[c & 15]; }
    }
    o[k] = 0;
    return k;
}

static uint32_t resp(tcp_conn_t *c, const uint8_t *d, uint32_t len)
{
    if (s_job < 0 || Net_TcpHandleOf(c) != s_job) { Net_TcpClose(c); return len; }
    const char *t = (const char *)d;
    uint32_t hend = 0, clen = 0;
    for (uint32_t i = 0; i + 3 < len; i++) if (!memcmp(t + i, "\r\n\r\n", 4)) { hend = i + 4; break; }
    if (!hend)
    {
        if (len < TCP_REQ_MAX) return 0;            /* header not complete yet */
        s_job_res = -1; Net_TcpClose(c); return len;
    }
    for (uint32_t i = 0; i + 15 < hend; i++)
        if (!strncasecmp(t + i, "Content-Length:", 15)) { clen = (uint32_t)atoi(t + i + 15); break; }
    if (hend + clen > len)
    {
        if (len < TCP_REQ_MAX) return 0;            /* body not complete yet */
        s_job_res = -1; Net_TcpClose(c); return len;
    }
    int code = !strncmp(t, "RTSP/1.0 ", 9) ? atoi(t + 9) : 0;
    rav_t *r = &s_rav[s_job_i];
    if (code == 200 && clen)
    {
        int e = Aes67_RavSdp(r->ip, r->name, t + hend, clen);
        s_job_res = e == 0 ? 1 : -2;
        if (e && (!r->logged || s_log))
            printf("RAV: '%s': not playable (%s)\r\n", r->name, e == -2 ? "unicast" : "no L16/L24 audio in the SDP");
    }
    else
    {
        s_job_res = -1;
        if (!r->logged || s_log) printf("RAV: '%s': DESCRIBE answered %d\r\n", r->name, code);
    }
    Net_TcpClose(c);
    return len;
}

static void job_end(uint32_t now)
{
    rav_t *r = &s_rav[s_job_i];
    if (r->used)
    {
        if (s_job_res > 0)
        {
            if (!r->ok || s_log) printf("RAV: '%s' described (%s:%u)\r\n", r->name, Net_IpStr(r->ip), r->port);
            r->ok = 1; r->fails = 0; r->logged = 0;
            r->t_next = now + REFRESH_MS;
            s_n_ok++;
        }
        else
        {
            if (s_job_res == 0 && (!r->logged || s_log)) printf("RAV: '%s': no answer from %s:%u\r\n", r->name, Net_IpStr(r->ip), r->port);
            r->logged = 1;
            if (r->fails < 4) r->fails++;
            if (s_job_res == -2) r->t_next = now + 600000u;   /* not playable: look again in 10 min */
            else r->t_next = now + (5000u << r->fails > 60000u ? 60000u : 5000u << r->fails);
            if (r->ok && s_job_res == -2) { Aes67_RavGone(r->ip, r->name); r->ok = 0; }   /* SDP changed to unplayable */
            s_n_fail++;
        }
    }
    s_job = -1; s_job_i = -1;
}

void Ravc_Poll(void)
{
    if (!Net_Ready()) return;
    uint32_t now = Sys_Ms();
    for (int i = 0; i < RAV_N; i++)
        if (s_rav[i].used && Sys_Due(now, s_rav[i].expire)) drop(&s_rav[i], "TTL expired");
    if (s_job >= 0)
    {
        if (s_job_res == 0 && Net_TcpAlive(s_job))
        {
            if (!Sys_Due(now, s_job_t + JOB_MS)) return;
            Net_TcpAbort(s_job);                    /* timeout */
        }
        job_end(now);                               /* answered (connection closes by itself) or gone */
    }
    for (int i = 0; i < RAV_N; i++)
    {
        rav_t *r = &s_rav[i];
        if (!r->used || !r->srv || !r->ip || !Sys_Due(now, r->t_next)) continue;
        char u[200];
        url_enc(u, sizeof(u), r->name);
        int n = snprintf(s_req, sizeof(s_req), "DESCRIBE rtsp://%s:%u/by-name/%s RTSP/1.0\r\nCSeq: %lu\r\n"
                         "Accept: application/sdp\r\nUser-Agent: D-FACE\r\n\r\n",
                         Net_IpStr(r->ip), r->port, u, (unsigned long)++s_cseq);
        if (n <= 0 || n >= (int)sizeof(s_req)) { r->t_next = now + REFRESH_MS; continue; }
        int h = Net_TcpConnect(r->ip, r->port, resp, s_req, (uint32_t)n);
        if (h < 0) { r->t_next = now + 1000u; return; }    /* no free connection: later */
        if (s_log) printf("RAV: DESCRIBE '%s' at %s:%u\r\n", r->name, Net_IpStr(r->ip), r->port);
        s_job = h; s_job_i = i; s_job_res = 0; s_job_t = now;
        return;                                     /* one at a time */
    }
}

void Ravc_Print(void)
{
    int n = 0;
    uint32_t now = Sys_Ms();
    for (int i = 0; i < RAV_N; i++)
    {
        const rav_t *r = &s_rav[i];
        if (!r->used) continue;
        printf("  '%s' %s:%u (%s) %s, ttl %lu s\r\n", r->name, Net_IpStr(r->ip), r->port, r->srv ? r->host : "no SRV yet",
               r->ok ? "playable" : r->fails ? "failed / not playable" : "pending", (unsigned long)((r->expire - now) / 1000u));
        n++;
    }
    if (!n) printf("  (no RAVENNA sessions found)\r\n");
    printf("  DESCRIBE ok %lu, failed %lu\r\n", (unsigned long)s_n_ok, (unsigned long)s_n_fail);
}
