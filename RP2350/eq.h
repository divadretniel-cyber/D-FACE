#ifndef EQ_H
#define EQ_H
#include <stdint.h>

/* Parametric EQ (RP core 0, inside tdm_link_produce, after the HP/LP filters):
 *   set 0 = main / room EQ on the selected outputs (mask bit 0..5 = Line 1-6, 8..11 = AES 1-4),
 *   set 1 = headphones (Phones L/R).
 * Up to EQ_BANDS peak / low-shelf / high-shelf bands per set, plus a preamp (headroom).
 * Cost (measured): ~36 cycles per band per channel -> the number of EQ channels is limited to
 * EQ_MAX_CH_96K at 96 kHz and EQ_MAX_CH_48K at 48 kHz (phones = 2, AES output = 2, Line = 1);
 * channels over the limit are left unprocessed (the MCU and the web page enforce the same rule). */
#define EQ_SETS        2
#define EQ_BANDS       12
#define EQ_MAX_CH_96K  4
#define EQ_MAX_CH_48K  9

enum { EQ_OFF, EQ_PEAK, EQ_LSHELF, EQ_HSHELF };

void eq_set_band(int set, int band, int type, float f, float gain_db, float q);
/* pre_db: attenuation before the EQ (manual preamp + gain staging), mk_db: the gain-staging part,
 * given back after the EQ on the processed channels (DAC attenuator / AES gain) */
void eq_set_cfg(int set, int on, uint32_t mask, float pre_db, float mk_db);
void eq_set_rate(int r96);
void eq_set_reserve(int n);                  /* channels taken off the limit (input effects, fx.c) */

/* one band of the filter (also used by fx.c); peak: m0 = 1, m2 = 0 */
typedef struct { float a1, a2, a3, m0, m1, m2; int slot, peak; } eq_band_t;
void eq_make_band(eq_band_t *b, int type, float f, float gain_db, float q);   /* at the current rate */

void eq_process_dac(uint32_t *o8);           /* Line 1-6 (main), Phones L/R (headphone set) */
void eq_process_aes(int32_t *lr8);           /* AES 1-4 L/R (main) */

#endif
