#ifndef DSP_H
#define DSP_H
#include <stdint.h>

/* Per-output high-pass / low-pass filters (RP core 0, inside tdm_link_produce).
 * 12 filter sets: 0..7 = DAC outputs (Line 1-6, Phones L/R), 8..11 = AES 1-4 (one set per
 * AES output, applied to its L and R channel). Each set: HP and LP, slope 0 = off, 1 = 6 dB
 * (1st order), 2 = 12 dB (Linkwitz-Riley 2 = 2 x 1st order), 3 = 24 dB (Linkwitz-Riley 4 =
 * 2 x 2nd-order Butterworth). Corner frequency index i: f = 20 Hz * 2^(i/12), i = 0..120
 * (20 Hz .. 20.48 kHz). Float biquads (DF2T), bilinear transform with pre-warping. */

#define DSP_SETS     12
#define DSP_FREQ_MAX 120

void dsp_set(int set, int hp_idx, int hp_slope, int lp_idx, int lp_slope);
void dsp_set_rate(int r96);                  /* recompute all coefficients (48 / 96 kHz) */

/* in place, 24-bit samples left-aligned in 32 bit */
void dsp_process_dac(uint32_t *o8);          /* sets 0..7 */
void dsp_process_aes(int32_t *lr8);          /* sets 8..11, lr8[2k], lr8[2k+1] = AES k+1 L/R */

#endif
