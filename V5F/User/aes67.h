#ifndef AES67_H
#define AES67_H
/*
 * aes67.h - AES67 / RAVENNA streams on the V5F.
 *   TX: one 8-channel L24 stream = the same channels as USB capture (inputs 1/2, loopback 3-8),
 *       48 frames per packet (1 ms at 48 kHz, 0.5 ms at 96 kHz), RTP timestamps from the media
 *       clock (mclk.c, a:mediaclk:direct=0), multicast 239.69.<ip3>.<ip4>:5004.
 *       Announced via SAP (239.255.255.255:9875) and RAVENNA (mDNS + RTSP DESCRIBE).
 *   RX: one stream picked from the SAP announcements (auto: the first that matches the sample
 *       rate, or chosen by name), up to 8 channels -> jitter buffer -> TDM TX ring (DAC/AES),
 *       played out at media time + link offset.
 * Active only while SHM.audio_src == AUDIO_SRC_AES67.
 */
#include <stdint.h>

void Aes67_Init(void);
void Aes67_Poll(void);
void Aes67_Command(const char *cmd);   /* console 'E...' */
void Aes67_PrintStatus(void);
int  Aes67_Active(void);               /* network audio mode on (USB playback must not write the TX ring) */

/* for mdns.c / RTSP */
int         Aes67_TxOn(void);          /* our stream is being sent */
const char *Aes67_TxName(void);
const char *Aes67_TxSdp(void);
uint32_t    Aes67_TxSdpSeq(void);      /* +1 when the SDP changes */
uint32_t    Aes67_TxGroup(void);
int         Aes67_TxChannels(void);
struct tcp_conn;
/* RTSP request handler (TCP 554, and RTSP requests arriving at the HTTP server on port 80) */
uint32_t    Aes67_RtspRx(struct tcp_conn *c, const uint8_t *req, uint32_t len);

/* for nmos.c (IS-05 receiver control) */
int  Aes67_RxConnect(const char *sdp, uint32_t len, const char *sender_id);
void Aes67_RxDisconnect(void);
int  Aes67_RxState(uint32_t *mcast, uint16_t *port, const char **sender_id);
/* IS-08 channel map (nmos.c): output slot 0..7 <- stream channel (0-based), -1 / OFF = silence */
#define AES67_MAP_OFF 0xFFu
void Aes67_SetMap(int out, int in_ch);
int  Aes67_GetMap(int out);
int  Aes67_RxChannels(void);         /* channels of the received / connected stream (0 = none) */
/* for ravc.c: SDP of a RAVENNA session found by mDNS (0 = ok, < 0 = not receivable) / its goodbye */
int  Aes67_RavSdp(uint32_t ip, const char *inst, const char *sdp, uint32_t len);
void Aes67_RavGone(uint32_t ip, const char *inst);

#endif
