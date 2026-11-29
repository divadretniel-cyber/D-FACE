#ifndef RTA_H
#define RTA_H
#include <stdint.h>

/* Real-time analyser for the V3F screensaver / RTA page and the web page (after USB_Test
 * src/rta.c): 8192-point Hann-windowed real FFT of a mono signal, 28 or 56 (SHM.rta_nb)
 * log-spaced bands 31.5 Hz..16 kHz, -60..0 dB, attack/decay ballistics + floating peak hold.
 * Results go to SHM.rta_lv / rta_pk (0..255), SHM.rta_nb_done, and SHM.rta_seq++ per spectrum
 * (every 42.7 ms).
 *
 * The V5F has no FPU in this build, so the FFT is fixed point (Q31, halved per stage) and runs
 * one bounded step per Rta_Poll() call, so the main loop never stalls the TDM meter ring. */

#define RTA_MAXB 56

void Rta_Init(void);                 /* tables (soft-float trig, a few tens of ms) */
void Rta_Push(int32_t mono24);       /* one 24-bit sample (from TdmLink_Poll) */
void Rta_Poll(void);                 /* main loop: one FFT step */
void Rta_SetRate(uint32_t rate);     /* recompute the band edges (48000 / 96000) */

#endif
