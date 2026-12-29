#ifndef RAVC_H
#define RAVC_H
/*
 * ravc.h - RAVENNA source client: sessions found by mDNS (_ravenna_session._sub._rtsp._tcp,
 * mdns.c browses and feeds the records in) are described with RTSP DESCRIBE
 * rtsp://<ip>:<SRV port>/by-name/<url-encoded name>; the SDP goes to aes67.c as a receivable
 * session (merged with the same stream seen through SAP).
 */
#include <stdint.h>

void Ravc_Poll(void);
/* from mdns.c (records of any response; ttl 0 = goodbye) */
void Ravc_Ptr(const char *inst, uint32_t ttl, uint32_t src_ip);
void Ravc_Srv(const char *inst, uint16_t port, const char *host, uint32_t ttl, uint32_t src_ip);
void Ravc_A(const char *host, uint32_t ip);
/* an instance whose SRV is still missing (mdns.c queries it), 0 = none; each one at most every 2 s */
const char *Ravc_Unresolved(void);
void Ravc_Print(void);
void Ravc_Log(int on);

#endif
