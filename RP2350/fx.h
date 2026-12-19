#ifndef FX_H
#define FX_H
#include <stdint.h>

/* Input effects for the direct monitor (RP core 0, inside tdm_link_produce, before the monitor mix):
 * per input low cut (12 or 18 dB/oct) -> FX_BANDS EQ bands -> compressor -> drive (harmonics). The channels sent to the PC as
 * capture 1/2 stay dry. Sample by sample, no look-ahead: no added latency.
 * EQ budget: an active input costs about one 12-band output-EQ channel (up to ~480 cycles with drive), so
 * it takes one channel off the output EQ limit (eq_set_reserve), two inputs at 96 kHz take three;
 * V3F peq.c uses the same rule. */
#define FX_INS    2
#define FX_BANDS  4

enum { FX_F_ON = 1, FX_F_LOWCUT = 2, FX_F_COMP = 4, FX_F_CAPTURE = 8 };

void fx_set_cfg(int in, int flags, float lowcut_hz, float thr_db, float ratio, float att_ms, float rel_ms,
                float makeup_db);
/* compressor types: how it reacts; the MCU turns the knobs of the modelled units into the parameters above.
 * FX_OPTO: wide knee, two-stage release that gets longer with sustained compression (LA-2A like),
 * FX_FET: small knee, fast, slight programme-dependent release (1176 like).
 * drive 0..100 (0 = off), tube: 0 = mostly 3rd harmonic, 1 = mostly 2nd; lc18: low cut 18 dB/oct */
enum { FX_CLEAN, FX_OPTO, FX_FET };
void fx_set_model(int in, int type, int tube, int drive, int lc18);
void fx_set_band(int in, int band, int type, float f, float gain_db, float q);   /* types as eq.h */
void fx_set_rate(int r96);

/* bit 0/1: input 1/2 is being processed (or still fading out) */
extern volatile uint32_t g_fx_run;
extern volatile uint32_t g_fx_capture;                /* processed inputs on link slots 6/7 (USB capture 7/8) */
void fx_poll(void);                                   /* main loop: EQ channels back after the fade-out */
void fx_process(float *in2);                          /* [0] = In 1, [1] = In 2, int32 units, in place */
uint32_t fx_gr(int in);                               /* gain reduction, 0.25 dB units, 0..255 */

#endif
