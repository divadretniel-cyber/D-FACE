#ifndef DAC_H
#define DAC_H
#include <stdint.h>
#include "hardware/i2c.h"

#define PCM3168A_ADDR  0x44

/* Start BCK/LRCK/DIN1 with the test tone, release RESET_DAC, configure the PCM3168A
 * (ADC section powered down, single rate, 24-bit I2S-mode TDM on DIN1).
 * Needs clk_sys = 294.912 MHz. Returns 0 if every I2C write/read-back matched. */
int dac_init(i2c_inst_t *i2c);

enum { DAC_SRC_MCU = 0, DAC_SRC_TONE = 1 };
void dac_set_source(int src);               /* restarts the DAC stream (short dropout) */

/* Read back and print the main PCM3168A registers. */
void dac_print_status(void);

/* Rebuild the test tone when g_dac_chmask (SWD-writable) changed. Call from the main loop. */
void dac_poll(void);
extern volatile uint32_t g_dac_chmask;

/* Volume from the MCU UI: PCM3168A attenuation codes (255 = 0 dB, -0.5 dB per step, < 54 = mute)
 * for Line 1-6 (ATDA1-6) and the headphones (ATDA7/8). Written by dac_poll(), one register
 * per call. */
void dac_set_att(uint8_t line, uint8_t hp);
void dac_set_trim(int ch, int steps);           /* per-output level trim Line 1-6, 0.5 dB steps (-100..+40) */
void dac_set_makeup(int ch, uint8_t steps);   /* EQ gain staging: 0.5 dB steps added back (eq.c) */

/* g_tdm_rx frame the DAC DMA is reading (MCU source) - for the producer's late-frame check */
uint32_t dac_read_frame(void);

/* Soft mute of all 8 DAC channels (reg 68), applied by dac_poll() */
void dac_mute(int on);

/* 0 = 48 kHz (single rate), 1 = 96 kHz (dual rate, DIN1 + DIN2); restarts the DAC stream */
void dac_set_rate(int r96);
extern uint32_t g_dac_ring[];

/* Read-back of regs 64/65/66/68/82 after init (also in g_diag[16..17]) */
extern volatile uint32_t g_dac_regs[2];

#endif
