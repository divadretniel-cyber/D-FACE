#ifndef MCLK_H
#define MCLK_H
/*
 * mclk.h - AES67 media clock: relates the TDM link frames (RP sample clock = Si5351 output 1)
 * to PTP time and steers the Si5351 PLLA so that the sample clock follows PTP.
 *
 *   media time of RX frame n (n = absolute frames received from the RP) = n + K
 *   media time of TX frame n (n = absolute frames sent to the RP)       = n + Ktx
 * where media time = PTP time * fs (the RTP timestamp with a:mediaclk:direct=0).
 * K is chosen once (acquisition) and a PI loop on the phase error steers the Si5351, so the
 * relation stays exact. Re-acquisition (PTP step, link restart) bumps Mclk_Seq().
 */
#include <stdint.h>

void     Mclk_Init(void);
void     Mclk_Poll(void);              /* every main-loop pass */
void     Mclk_Steer(int on);           /* 1: follow PTP (AES67 mode), 0: hold the current frequency */
int      Mclk_Valid(void);             /* K known: timestamps usable */
int      Mclk_Locked(void);            /* phase error small and stable */
uint32_t Mclk_Seq(void);               /* +1 per (re)acquisition */
uint64_t Mclk_RxFrames(void);          /* absolute RX frames completed (whole frames) */
uint64_t Mclk_TxFrames(void);          /* absolute TX frame the DMA reads now */
uint32_t Mclk_RxMedia(uint64_t n);     /* media time (RTP ts, offset 0) of RX frame n */
uint32_t Mclk_TxMedia(uint64_t n);     /* media time of TX frame n */
void     Mclk_PrintStatus(void);

#endif
