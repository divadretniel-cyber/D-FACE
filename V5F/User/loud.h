#ifndef LOUD_H
#define LOUD_H
#include <stdint.h>

/* Loudness (BS.1770 K-weighting) and L/R correlation of the RTA source, in 100 ms blocks ->
 * SHM.loud_blk / loud_seq (see ipc_shared.h). The web page builds momentary / short-term /
 * integrated LUFS and the correlation meter from the blocks. Fixed point (no FPU in this build). */
void Loud_SetRate(uint32_t rate);              /* 48000 / 96000: filter coefficients, block size */
void Loud_Push(int32_t l24, int32_t r24);      /* one stereo frame, 24-bit samples (TdmLink_Poll) */

#endif
