#ifndef PTP_H
#define PTP_H
/*
 * ptp.h - IEEE 1588-2008 (PTPv2) ordinary clock over UDP/IPv4, E2E delay mechanism, hardware
 * timestamps (eth.c). Best master clock algorithm: becomes slave of a better grandmaster,
 * otherwise master itself (two-step Sync + Follow_Up, Announce, Delay_Resp).
 * AES67 media profile defaults: domain 0, Sync 1/8 s, Announce 2 s, receipt timeout 3.
 */
#include <stdint.h>

enum { PTP_INIT = 0, PTP_LISTENING, PTP_MASTER, PTP_SLAVE };

void Ptp_Init(void);
void Ptp_Poll(void);

int      Ptp_State(void);
int      Ptp_Locked(void);              /* slave: servo settled; master: always 1 */
int32_t  Ptp_OffsetNs(void);            /* last filtered offset from the master (slave) */
int32_t  Ptp_DelayNs(void);             /* mean path delay */
int32_t  Ptp_FreqPpb(void);             /* slave: integral part of the servo (master - own crystal), ppb */
uint32_t Ptp_StepCount(void);           /* +1 per clock step (phase jump) */
void     Ptp_GmId(uint8_t id[8]);       /* current grandmaster identity (own when master) */
uint32_t Ptp_GmSeq(void);               /* +1 when the grandmaster changes */
uint8_t  Ptp_Domain(void);
void     Ptp_SetPriority1(uint8_t p1);  /* own priority1 (default 254: any other grandmaster wins) */
void     Ptp_PrintStatus(void);

#endif
