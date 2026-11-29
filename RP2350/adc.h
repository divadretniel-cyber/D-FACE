#ifndef ADC_H
#define ADC_H
#include <stdint.h>
#include "hardware/i2c.h"

#define PCM5140_ADDR  0x4C

/* Start BCLK/FSYNC (I2S 64 fS, pio1), release SHDNZ, configure the PCM5140-Q1
 * (AREG internal, I2S 32 bit, ch1/ch2 differential line inputs 20 kOhm, AC-coupled,
 * INCAP quick-charge 50 ms) and power it up. Returns 0 when the status registers
 * show both channels running at 48 kHz / ratio 64. */
int  adc_init(i2c_inst_t *i2c);

#define ADC_RING_FRAMES 4096u            /* L/R word pairs in the capture DMA ring */
const uint32_t *adc_ring(void);
void adc_set_rate(int r96);             /* 0 = 48 kHz, 1 = 96 kHz (BCLK 64 fS) */
uint32_t adc_write_frame(void);           /* frame the ADC DMA is writing */

/* Accumulate peak/RMS from the DMA ring. Call often from the main loop. */
void adc_poll(void);

/* Peak |sample| (24-bit, 0..0x7FFFFF) per channel since the last call (read-and-clear),
 * for the MCU level meter (sent as "#M <ch1 hex> <ch2 hex>" over the control UART). */


/* Print levels since the last call (dBFS) + status registers, then restart the meter. */
void adc_print_status(void);

/* Latest meter result for SWD readers: [0] = ch1 peak, [1] = ch1 rms, [2] = ch2 peak,
 * [3] = ch2 rms, in 0.1 dBFS units as int32 (e.g. -123 = -12.3 dBFS), [4] = status regs. */
extern volatile int32_t g_adc_meter[5];

#endif
