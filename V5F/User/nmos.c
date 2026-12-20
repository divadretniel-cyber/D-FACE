/*
 * nmos.c - minimal NMOS node: IS-04 Node API v1.3 (peer-to-peer, advertised as _nmos-node._tcp by
 * mdns.c) and IS-05 Connection API v1.1 for one receiver and one sender, HTTP on TCP port 80.
 * Enough for controllers that work without a registry (FreeAES67's routing matrix): they list
 * devices/senders/receivers, read the sender SDP (manifest_href) and PATCH the receiver's staged
 * parameters with a transport_file (SDP) + master_enable, activate_immediate.
 * IDs are fixed UUIDs derived from the MAC. Every reply closes the connection.
 */
#include <string.h>
#include <stdlib.h>
#include <strings.h>
#include "debug.h"
#include "nmos.h"
#include "net.h"
#include "ptp.h"
#include "aes67.h"
#include "eth.h"
#include "../../V3F/User/ipc_shared.h"

#define HTTP_PORT 80

enum { ID_NODE, ID_DEVICE, ID_SOURCE, ID_FLOW, ID_SENDER, ID_RECEIVER, ID_N };
static char s_id[ID_N][37];
static uint32_t s_rx_ver = 1;
static char s_out[1400];
static char s_body[1200];
static uint8_t s_log;                  /* log requests: console En1 / En0 */
void Nmos_Log(int on) { s_log = (uint8_t)on; }

static void make_ids(void)
{
    static const uint32_t pre[ID_N] = { 0x4e4f4445, 0x44455643, 0x53524345, 0x464c4f57, 0x53454e44, 0x52454356 };
    const uint8_t *m = g_net.mac;
    for (int i = 0; i < ID_N; i++)
        sprintf(s_id[i], "%08lx-6a67-4%03x-8%03x-%02x%02x%02x%02x%02x%02x", (unsigned long)pre[i], 0x417, i,
                m[0], m[1], m[2], m[3], m[4], m[5]);
}

static const char *ipstr(void) { return Net_IpStr(g_net.ip); }

/* ------------------------------------------------------------------ JSON helpers */
/* value after "key": in a JSON text (very small parser: first occurrence) */
static const char *jfind(const char *j, const char *key)
{
    char k[40];
    snprintf(k, sizeof(k), "\"%s\"", key);
    const char *p = strstr(j, k);
    if (!p) return 0;
    p += strlen(k);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return 0;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return p;
}

/* JSON string at p ("...") -> unescaped into o; returns length or -1 (not a string, e.g. null) */
static int jstr(const char *p, char *o, int n)
{
    if (!p || *p != '"') return -1;
    int k = 0;
    for (p++; *p && *p != '"' && k < n - 1; p++)
    {
        if (*p != '\\') { o[k++] = *p; continue; }
        p++;
        if (*p == 'n') o[k++] = '\n';
        else if (*p == 'r') o[k++] = '\r';
        else if (*p == 't') o[k++] = '\t';
        else if (*p == 'u') { o[k++] = '?'; for (int i = 0; i < 4 && p[1]; i++) p++; }
        else if (*p) o[k++] = *p;
        else break;
    }
    o[k] = 0;
    return k;
}

/* ------------------------------------------------------------------ resources */
static int res_header(char *b, int n, int idx, const char *label)
{
    return snprintf(b, n, "{\"id\":\"%s\",\"version\":\"1767225600:%lu\",\"label\":\"%s\",\"description\":\"%s\",\"tags\":{}",
                    s_id[idx], (unsigned long)(idx == ID_RECEIVER ? s_rx_ver : idx == ID_SENDER ? Aes67_TxSdpSeq() : 0),
                    label, label);
}

static int r_self(char *b, int n)
{
    uint8_t gm[8];
    Ptp_GmId(gm);
    const uint8_t *m = g_net.mac;
    int k = res_header(b, n, ID_NODE, g_net.host);
    k += snprintf(b + k, n - k, ",\"href\":\"http://%s/\",\"hostname\":\"%s.local\",\"caps\":{},"
                  "\"api\":{\"versions\":[\"v1.3\"],\"endpoints\":[{\"host\":\"%s\",\"port\":%d,\"protocol\":\"http\",\"authorization\":false}]},"
                  "\"services\":[],\"clocks\":[{\"name\":\"clk0\",\"ref_type\":\"ptp\",\"traceable\":false,\"version\":\"IEEE1588-2008\","
                  "\"gmid\":\"%02x-%02x-%02x-%02x-%02x-%02x-%02x-%02x\",\"locked\":%s}],"
                  "\"interfaces\":[{\"chassis_id\":null,\"port_id\":\"%02x-%02x-%02x-%02x-%02x-%02x\",\"name\":\"eth0\"}]}",
                  ipstr(), g_net.host, ipstr(), HTTP_PORT, gm[0], gm[1], gm[2], gm[3], gm[4], gm[5], gm[6], gm[7],
                  Ptp_Locked() ? "true" : "false", m[0], m[1], m[2], m[3], m[4], m[5]);
    return k;
}

static int r_device(char *b, int n)
{
    int k = res_header(b, n, ID_DEVICE, g_net.host);
    k += snprintf(b + k, n - k, ",\"type\":\"urn:x-nmos:device:generic\",\"node_id\":\"%s\",\"senders\":[\"%s\"],\"receivers\":[\"%s\"],"
                  "\"controls\":[{\"type\":\"urn:x-nmos:control:sr-ctrl/v1.1\",\"href\":\"http://%s/x-nmos/connection/v1.1/\",\"authorization\":false},"
                  "{\"type\":\"urn:x-nmos:control:cm-ctrl/v1.0\",\"href\":\"http://%s/x-nmos/channelmapping/v1.0/\",\"authorization\":false}]}",
                  s_id[ID_NODE], s_id[ID_SENDER], s_id[ID_RECEIVER], ipstr(), ipstr());
    return k;
}

static int r_source(char *b, int n)
{
    static const char *const ch[8] = { "In 1", "In 2", "Line 1", "Line 2", "Line 3", "Line 4", "Line 5", "Line 6" };
    int k = res_header(b, n, ID_SOURCE, "Inputs");
    k += snprintf(b + k, n - k, ",\"caps\":{},\"device_id\":\"%s\",\"parents\":[],\"clock_name\":\"clk0\",\"format\":\"urn:x-nmos:format:audio\",\"channels\":[",
                  s_id[ID_DEVICE]);
    for (int i = 0; i < Aes67_TxChannels(); i++) k += snprintf(b + k, n - k, "%s{\"label\":\"%s\"}", i ? "," : "", ch[i]);
    k += snprintf(b + k, n - k, "]}");
    return k;
}

static int r_flow(char *b, int n)
{
    int k = res_header(b, n, ID_FLOW, Aes67_TxName());
    k += snprintf(b + k, n - k, ",\"source_id\":\"%s\",\"device_id\":\"%s\",\"parents\":[],\"format\":\"urn:x-nmos:format:audio\","
                  "\"sample_rate\":{\"numerator\":%lu},\"media_type\":\"audio/L24\",\"bit_depth\":24}",
                  s_id[ID_SOURCE], s_id[ID_DEVICE], (unsigned long)SHM.sample_rate);
    return k;
}

static int r_sender(char *b, int n)
{
    int k = res_header(b, n, ID_SENDER, Aes67_TxName());
    k += snprintf(b + k, n - k, ",\"flow_id\":\"%s\",\"transport\":\"urn:x-nmos:transport:rtp.mcast\",\"device_id\":\"%s\","
                  "\"manifest_href\":\"http://%s/x-nmos/sdp/tx.sdp\",\"interface_bindings\":[\"eth0\"],"
                  "\"subscription\":{\"receiver_id\":null,\"active\":%s}}",
                  s_id[ID_FLOW], s_id[ID_DEVICE], ipstr(), Aes67_TxOn() ? "true" : "false");
    return k;
}

static int r_receiver(char *b, int n)
{
    uint32_t mc; uint16_t port; const char *snd;
    int on = Aes67_RxState(&mc, &port, &snd);
    char lbl[40];
    snprintf(lbl, sizeof(lbl), "%s In", g_net.host);
    int k = res_header(b, n, ID_RECEIVER, lbl);
    k += snprintf(b + k, n - k, ",\"device_id\":\"%s\",\"transport\":\"urn:x-nmos:transport:rtp.mcast\",\"interface_bindings\":[\"eth0\"],"
                  "\"subscription\":{\"sender_id\":%s%s%s,\"active\":%s},\"format\":\"urn:x-nmos:format:audio\","
                  "\"caps\":{\"media_types\":[\"audio/L24\",\"audio/L16\"]}}",
                  s_id[ID_DEVICE], snd[0] ? "\"" : "", snd[0] ? snd : "null", snd[0] ? "\"" : "", on ? "true" : "false");
    return k;
}

/* IS-05 receiver params (staged = active: activate_immediate only) */
static int r_rx_params(char *b, int n)
{
    uint32_t mc; uint16_t port; const char *snd;
    int on = Aes67_RxState(&mc, &port, &snd);
    return snprintf(b, n, "{\"sender_id\":%s%s%s,\"master_enable\":%s,\"activation\":{\"mode\":null,\"requested_time\":null,\"activation_time\":null},"
                    "\"transport_params\":[{\"source_ip\":null,\"multicast_ip\":%s%s%s,\"interface_ip\":\"%s\",\"destination_port\":%u,\"rtp_enabled\":%s}],"
                    "\"transport_file\":{\"data\":null,\"type\":null}}",
                    snd[0] ? "\"" : "", snd[0] ? snd : "null", snd[0] ? "\"" : "", on ? "true" : "false",
                    mc ? "\"" : "", mc ? Net_IpStr(mc) : "null", mc ? "\"" : "", ipstr(), port ? port : 5004, on ? "true" : "false");
}

static int r_tx_params(char *b, int n)
{
    uint32_t g = Aes67_TxGroup();
    return snprintf(b, n, "{\"receiver_id\":null,\"master_enable\":%s,\"activation\":{\"mode\":null,\"requested_time\":null,\"activation_time\":null},"
                    "\"transport_params\":[{\"source_ip\":\"%s\",\"destination_ip\":\"%s\",\"source_port\":5004,\"destination_port\":5004,\"rtp_enabled\":%s}]}",
                    Aes67_TxOn() ? "true" : "false", ipstr(), Net_IpStr(g), Aes67_TxOn() ? "true" : "false");
}

/* ------------------------------------------------------------------ HTTP */
static void reply(tcp_conn_t *c, int code, const char *type, const char *body, int len)
{
    const char *txt = code == 200 ? "OK" : code == 404 ? "Not Found" : code == 400 ? "Bad Request" :
                      code == 405 ? "Method Not Allowed" : code == 204 ? "No Content" : "Internal Server Error";
    int k = snprintf(s_out, sizeof(s_out), "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %d\r\n"
                     "Access-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n", code, txt, type, len);
    if (k + len > (int)sizeof(s_out)) { k = snprintf(s_out, sizeof(s_out), "HTTP/1.1 500 Too Big\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"); len = 0; }
    memcpy(s_out + k, body, (size_t)len);
    Net_TcpSendClose(c, s_out, (uint32_t)(k + len));
}

static void json(tcp_conn_t *c, int code, const char *b) { reply(c, code, "application/json", b, (int)strlen(b)); }

static void list1(tcp_conn_t *c, int (*f)(char *, int))   /* "[ resource ]" */
{
    s_body[0] = '[';
    int k = 1 + f(s_body + 1, (int)sizeof(s_body) - 3);
    s_body[k++] = ']';
    s_body[k] = 0;
    json(c, 200, s_body);
}

static int path_is(const char *p, const char *want)        /* ignores a trailing '/' and a query */
{
    size_t n = strlen(want);
    return !strncmp(p, want, n) && (p[n] == 0 || p[n] == '?' || (p[n] == '/' && (p[n + 1] == 0 || p[n + 1] == '?')));
}

static void patch_rx(tcp_conn_t *c, const char *body)
{
    const char *me = jfind(body, "master_enable");
    int enable = me && !strncmp(me, "true", 4);
    const char *tf = jfind(body, "transport_file");
    char snd[40] = "";
    jstr(jfind(body, "sender_id"), snd, sizeof(snd));
    int rc = 0;
    if (me && !enable) Aes67_RxDisconnect();
    else if (tf)
    {
        static char sdp[900];
        const char *d = jfind(tf, "data");
        int n = jstr(d, sdp, sizeof(sdp));
        if (n > 0) rc = Aes67_RxConnect(sdp, (uint32_t)n, snd);
        else if (!enable) rc = 0;
        else rc = -1;
    }
    s_rx_ver++;
    if (rc < 0)
    {
        json(c, 400, rc == -2 ? "{\"code\":400,\"error\":\"sample rate does not match the device\",\"debug\":null}"
                              : "{\"code\":400,\"error\":\"no usable SDP (L16/L24 multicast)\",\"debug\":null}");
        return;
    }
    r_rx_params(s_body, sizeof(s_body));
    json(c, 200, s_body);
}

/* ------------------------------------------------------------------ IS-08 channel mapping v1.0 */
/* One input "rx" (parent: our receiver, channels = the received stream's) and one output "out"
 * (the 8 playback slots: Line 1-6, Phones L/R as routed on the device). out channel k <- rx channel
 * Aes67_GetMap(k) or silence. Activations are immediate only. */
static const char *const OUT_CH[8] = { "Line 1", "Line 2", "Line 3", "Line 4", "Line 5", "Line 6", "Phones L", "Phones R" };

static int cm_map(char *b, int n)                 /* {"out":{"0":{"input":"rx","channel_index":0},...}} */
{
    int k = snprintf(b, n, "{\"out\":{");
    for (int i = 0; i < 8; i++)
    {
        int m = Aes67_GetMap(i);
        if (m >= 0) k += snprintf(b + k, n - k, "%s\"%d\":{\"input\":\"rx\",\"channel_index\":%d}", i ? "," : "", i, m);
        else k += snprintf(b + k, n - k, "%s\"%d\":{\"input\":null,\"channel_index\":null}", i ? "," : "", i);
    }
    k += snprintf(b + k, n - k, "}}");
    return k;
}

static void cm_activate(tcp_conn_t *c, const char *body)
{
    const char *a = strstr(body, "\"action\"");
    const char *o = a ? strstr(a, "\"out\"") : 0;
    if (!o) { json(c, 400, "{\"code\":400,\"error\":\"no action for output 'out'\",\"debug\":null}"); return; }
    o = strchr(o, '{');
    if (!o) { json(c, 400, "{\"code\":400,\"error\":\"bad action\",\"debug\":null}"); return; }
    const char *e = o;                            /* end of the "out" object */
    for (int depth = 0; *e; e++) { if (*e == '{') depth++; else if (*e == '}' && --depth == 0) break; }
    char obj[700];
    int n = (int)(e - o + 1) < (int)sizeof(obj) - 1 ? (int)(e - o + 1) : (int)sizeof(obj) - 1;
    memcpy(obj, o, (size_t)n);
    obj[n] = 0;
    int nch = Aes67_RxChannels();
    for (int i = 0; i < 8; i++)
    {
        char key[8];
        snprintf(key, sizeof(key), "\"%d\"", i);
        const char *p = strstr(obj, key);
        if (!p) continue;
        const char *in = jfind(p, "input"), *ci = jfind(p, "channel_index");
        if (!in || !strncmp(in, "null", 4) || !ci || !strncmp(ci, "null", 4)) { Aes67_SetMap(i, -1); continue; }
        int ch = atoi(ci);
        if (strncmp(in, "\"rx\"", 4) || ch < 0 || (nch && ch >= nch))
        { json(c, 400, "{\"code\":400,\"error\":\"unknown input or channel\",\"debug\":null}"); return; }
        Aes67_SetMap(i, ch);
    }
    printf("NMOS: channel map");
    for (int i = 0; i < 8; i++) printf(" %d", Aes67_GetMap(i) + 1);
    printf("\r\n");
    int k = snprintf(s_body, sizeof(s_body), "{\"act1\":{\"activation\":{\"mode\":\"activate_immediate\",\"requested_time\":null,"
                     "\"activation_time\":null},\"action\":");
    k += cm_map(s_body + k, (int)sizeof(s_body) - k - 2);
    snprintf(s_body + k, sizeof(s_body) - k, "}}");
    json(c, 200, s_body);
}

static int cm_handle(tcp_conn_t *c, const char *method, const char *path, const char *body)
{
    const char *base = "/x-nmos/channelmapping/v1.0";
    size_t bl = strlen(base);
    if (path_is(path, "/x-nmos/channelmapping")) { json(c, 200, "[\"v1.0/\"]"); return 1; }
    if (strncmp(path, base, bl) || (path[bl] && path[bl] != '/')) return 0;
    const char *p = path + bl;
    if (*p == '/') p++;
    if (!strcmp(method, "POST"))
    {
        if (path_is(p, "map/activations")) cm_activate(c, body);
        else json(c, 405, "{\"code\":405,\"error\":\"method not allowed\",\"debug\":null}");
        return 1;
    }
    int nch = Aes67_RxChannels();
    if (!nch) nch = 8;
    if (!*p) json(c, 200, "[\"inputs/\",\"outputs/\",\"map/\",\"io/\"]");
    else if (path_is(p, "inputs")) json(c, 200, "[\"rx/\"]");
    else if (path_is(p, "outputs")) json(c, 200, "[\"out/\"]");
    else if (path_is(p, "map")) json(c, 200, "[\"activations/\",\"active/\"]");
    else if (path_is(p, "map/activations")) json(c, 200, "{}");
    else if (path_is(p, "inputs/rx")) json(c, 200, "[\"properties/\",\"parent/\",\"channels/\",\"caps/\"]");
    else if (path_is(p, "inputs/rx/properties")) json(c, 200, "{\"name\":\"Network In\",\"description\":\"AES67 receiver\"}");
    else if (path_is(p, "inputs/rx/parent"))
    { snprintf(s_body, sizeof(s_body), "{\"id\":\"%s\",\"type\":\"receiver\"}", s_id[ID_RECEIVER]); json(c, 200, s_body); }
    else if (path_is(p, "inputs/rx/caps")) json(c, 200, "{\"reordering\":true,\"block_size\":1}");
    else if (path_is(p, "inputs/rx/channels"))
    {
        int k = snprintf(s_body, sizeof(s_body), "[");
        for (int i = 0; i < nch && k < (int)sizeof(s_body) - 24; i++) k += snprintf(s_body + k, sizeof(s_body) - k, "%s{\"label\":\"%d\"}", i ? "," : "", i + 1);
        snprintf(s_body + k, sizeof(s_body) - k, "]");
        json(c, 200, s_body);
    }
    else if (path_is(p, "outputs/out")) json(c, 200, "[\"properties/\",\"sourceid/\",\"channels/\",\"caps/\"]");
    else if (path_is(p, "outputs/out/properties")) json(c, 200, "{\"name\":\"Outputs\",\"description\":\"Line 1-6, Phones L/R\"}");
    else if (path_is(p, "outputs/out/sourceid")) json(c, 200, "null");
    else if (path_is(p, "outputs/out/caps")) json(c, 200, "{\"routable_inputs\":null}");
    else if (path_is(p, "outputs/out/channels"))
    {
        int k = snprintf(s_body, sizeof(s_body), "[");
        for (int i = 0; i < 8; i++) k += snprintf(s_body + k, sizeof(s_body) - k, "%s{\"label\":\"%s\"}", i ? "," : "", OUT_CH[i]);
        snprintf(s_body + k, sizeof(s_body) - k, "]");
        json(c, 200, s_body);
    }
    else if (path_is(p, "map/active"))
    {
        int k = snprintf(s_body, sizeof(s_body), "{\"activation\":{\"mode\":null,\"requested_time\":null,\"activation_time\":null},\"map\":");
        k += cm_map(s_body + k, (int)sizeof(s_body) - k - 2);
        snprintf(s_body + k, sizeof(s_body) - k, "}");
        json(c, 200, s_body);
    }
    else json(c, 404, "{\"code\":404,\"error\":\"not found\",\"debug\":null}");
    return 1;
}

static uint32_t http_rx(tcp_conn_t *c, const uint8_t *req, uint32_t len)
{
    const char *r = (const char *)req;
    uint32_t hend = 0;
    for (uint32_t i = 0; i + 3 < len; i++) if (!memcmp(r + i, "\r\n\r\n", 4)) { hend = i + 4; break; }
    if (!hend) return len >= TCP_REQ_MAX ? len : 0;
    uint32_t clen = 0;
    for (uint32_t i = 0; i + 15 < hend; i++)
        if ((r[i] == 'C' || r[i] == 'c') && !strncasecmp(r + i, "Content-Length:", 15))
        {
            /* digits only: a negative or huge value must not wrap the completeness check below */
            const char *p = r + i + 15;
            while (*p == ' ' || *p == '\t') p++;
            if (*p < '0' || *p > '9') { json(c, 400, "{\"code\":400,\"error\":\"bad Content-Length\",\"debug\":null}"); return len; }
            while (*p >= '0' && *p <= '9' && clen <= TCP_REQ_MAX) clen = clen * 10u + (uint32_t)(*p++ - '0');
            break;
        }
    if (clen > TCP_REQ_MAX - hend)                                    /* can never fit in the request buffer */
    { json(c, 400, "{\"code\":400,\"error\":\"request too big\",\"debug\":null}"); return len; }
    if (hend + clen > len) return len >= TCP_REQ_MAX ? len : 0;       /* body not complete yet */

    char method[8], path[128];
    int i = 0, j = 0;
    while (i < 7 && r[i] && r[i] != ' ') { method[i] = r[i]; i++; }
    method[i] = 0;
    while (r[i] == ' ') i++;
    while (j < 127 && r[i] && r[i] != ' ' && r[i] != '\r') path[j++] = r[i++];
    path[j] = 0;
    static char body[1100];
    uint32_t bl = clen < sizeof(body) - 1 ? clen : sizeof(body) - 1;
    memcpy(body, r + hend, bl);
    body[bl] = 0;

    const char *n13 = "/x-nmos/node/v1.3/", *c11 = "/x-nmos/connection/v1.1/";
    char rxb[100], txb[100];                    /* .../single/receivers/<id>, .../single/senders/<id> */
    snprintf(rxb, sizeof(rxb), "%ssingle/receivers/%s", c11, s_id[ID_RECEIVER]);
    snprintf(txb, sizeof(txb), "%ssingle/senders/%s", c11, s_id[ID_SENDER]);
    const char *sub = 0;                        /* sub-resource of our receiver / sender ("" = listing) */
    int rx = 0;
    size_t lr = strlen(rxb), lt = strlen(txb);
    if (!strncmp(path, rxb, lr) && (path[lr] == 0 || path[lr] == '/' || path[lr] == '?')) { rx = 1; sub = path + lr; }
    else if (!strncmp(path, txb, lt) && (path[lt] == 0 || path[lt] == '/' || path[lt] == '?')) { rx = 0; sub = path + lt; }
    if (sub && *sub == '/') sub++;
    int get = !strcmp(method, "GET") || !strcmp(method, "HEAD");
    if (s_log) printf("NMOS: %s %s\r\n", method, path);

    if (!strcmp(method, "OPTIONS")) reply(c, 200, "text/plain", "", 0);
    else if (cm_handle(c, method, path, body)) { }
    else if (!strcmp(method, "PATCH") && sub && path_is(sub, "staged"))
    {
        if (rx) patch_rx(c, body);
        else { r_tx_params(s_body, sizeof(s_body)); json(c, 200, s_body); }   /* sender: fixed parameters */
    }
    else if (!get) json(c, 405, "{\"code\":405,\"error\":\"method not allowed\",\"debug\":null}");
    else if (sub)
    {
        if (!*sub || *sub == '?') json(c, 200, rx ? "[\"constraints/\",\"staged/\",\"active/\",\"transportfile/\"]"
                                                 : "[\"constraints/\",\"staged/\",\"active/\",\"transportfile/\",\"transporttype/\"]");
        else if (path_is(sub, "staged") || path_is(sub, "active"))
        { if (rx) r_rx_params(s_body, sizeof(s_body)); else r_tx_params(s_body, sizeof(s_body)); json(c, 200, s_body); }
        else if (path_is(sub, "constraints")) json(c, 200, "[{}]");
        else if (path_is(sub, "transporttype")) json(c, 200, "\"urn:x-nmos:transport:rtp\"");
        else if (path_is(sub, "transportfile") && !rx && Aes67_TxOn())
            reply(c, 200, "application/sdp", Aes67_TxSdp(), (int)strlen(Aes67_TxSdp()));
        else json(c, 404, "{\"code\":404,\"error\":\"not found\",\"debug\":null}");
    }
    else if (path_is(path, "") || path_is(path, "/x-nmos")) json(c, 200, "[\"node/\",\"connection/\",\"channelmapping/\"]");
    else if (path_is(path, "/x-nmos/node")) json(c, 200, "[\"v1.3/\"]");
    else if (path_is(path, "/x-nmos/node/v1.3"))
        json(c, 200, "[\"self/\",\"devices/\",\"sources/\",\"flows/\",\"senders/\",\"receivers/\"]");
    else if (!strncmp(path, n13, strlen(n13)))
    {
        const char *p = path + strlen(n13);
        if (path_is(p, "self")) { r_self(s_body, sizeof(s_body)); json(c, 200, s_body); }
        else if (path_is(p, "devices")) list1(c, r_device);
        else if (path_is(p, "sources")) list1(c, r_source);
        else if (path_is(p, "flows")) list1(c, r_flow);
        else if (path_is(p, "senders")) list1(c, r_sender);
        else if (path_is(p, "receivers")) list1(c, r_receiver);
        else if (!strncmp(p, "devices/", 8) && strstr(p, s_id[ID_DEVICE])) { r_device(s_body, sizeof(s_body)); json(c, 200, s_body); }
        else if (!strncmp(p, "senders/", 8) && strstr(p, s_id[ID_SENDER])) { r_sender(s_body, sizeof(s_body)); json(c, 200, s_body); }
        else if (!strncmp(p, "receivers/", 10) && strstr(p, s_id[ID_RECEIVER])) { r_receiver(s_body, sizeof(s_body)); json(c, 200, s_body); }
        else if (!strncmp(p, "sources/", 8) && strstr(p, s_id[ID_SOURCE])) { r_source(s_body, sizeof(s_body)); json(c, 200, s_body); }
        else if (!strncmp(p, "flows/", 6) && strstr(p, s_id[ID_FLOW])) { r_flow(s_body, sizeof(s_body)); json(c, 200, s_body); }
        else json(c, 404, "{\"code\":404,\"error\":\"not found\",\"debug\":null}");
    }
    else if (path_is(path, "/x-nmos/sdp/tx.sdp"))
    {
        if (Aes67_TxOn()) reply(c, 200, "application/sdp", Aes67_TxSdp(), (int)strlen(Aes67_TxSdp()));
        else json(c, 404, "{\"code\":404,\"error\":\"sender not active\",\"debug\":null}");
    }
    else if (path_is(path, "/x-nmos/connection")) json(c, 200, "[\"v1.1/\"]");
    else if (path_is(path, "/x-nmos/connection/v1.1")) json(c, 200, "[\"bulk/\",\"single/\"]");
    else if (path_is(path, "/x-nmos/connection/v1.1/single")) json(c, 200, "[\"senders/\",\"receivers/\"]");
    else if (path_is(path, "/x-nmos/connection/v1.1/single/receivers"))
    { snprintf(s_body, sizeof(s_body), "[\"%s/\"]", s_id[ID_RECEIVER]); json(c, 200, s_body); }
    else if (path_is(path, "/x-nmos/connection/v1.1/single/senders"))
    { snprintf(s_body, sizeof(s_body), "[\"%s/\"]", s_id[ID_SENDER]); json(c, 200, s_body); }
    else json(c, 404, "{\"code\":404,\"error\":\"not found\",\"debug\":null}");
    return hend + clen;
}

void Nmos_Init(void)
{
    make_ids();
    Net_TcpListen(HTTP_PORT, http_rx);
}
