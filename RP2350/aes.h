#ifndef AES_H
#define AES_H
#include <stdint.h>

/* Four AES3 outputs (GPIO0..3 = AES1..4 -> CA-IF4820 -> transformer -> XLR n via the SW_OUTn
 * relay on the MCU). One pio2 SM, biphase-mark encoding on core 1 (DMA IRQ), 48 kHz,
 * professional channel status (48 kHz, 24 bit, stereo). See aes.c. */

/* Start core 1 with the encoder. Needs clk_sys = 294.912 MHz. Outputs are silent until a
 * source is set and the producer pushes frames. */
void aes_init(void);

/* Core 0, once per audio frame (from tdm_link_produce): the 8 unrouted USB playback channels
 * (24-in-32 left-aligned). */
void aes_push_frame(const uint32_t *usb8, uint32_t mon_mask4, const float *mon_in3);   /* mon: bit k = AES k+1 */

/* Source per output: 0 = off (line idle), 1..4 = USB pair 1/2, 3/4, 5/6, 7/8. */
void aes_set_source(int out, int pair);

/* Volume as a PCM3168A attenuation code (255 = 0 dB, -0.5 dB per step, < 54 = mute), the
 * same value the Line outputs get. Ramped on core 1; 0 dB is bit-exact. */
void aes_set_att(uint8_t code);
void aes_set_polarity(uint32_t mask);    /* bit k: AES k inverted */
void aes_set_trim(int out, float db);          /* per-output level trim, dB (-50..+20) */
void aes_set_makeup(int out, float gain);     /* EQ gain staging per AES output (eq.c), >= 1 */

/* 0 = 48 kHz, 1 = 96 kHz (chip clock clk_sys / 24 or / 12, channel status) */
void aes_set_rate(int r96);

/* Diagnostics (SWD-readable): TX FIFO stalls, ring underruns, ring resyncs, blocks encoded */
extern volatile uint32_t g_aes_stat[4];

#endif
