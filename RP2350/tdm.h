#ifndef TDM_H
#define TDM_H
#include <stdint.h>

#define TDM_RX_FRAMES     64u    /* ring of 64 frames x 8 slots x 4 bytes = 2 KiB */
#define TDM_RX_RING_BITS  11u    /* log2(2048) */

#define LINK_TX_FRAMES    256u   /* RP -> MCU ring: 256 frames = 8 KiB */
#define LINK_TX_RING_BITS 13u
/* frames kept ready ahead of the spi_out DMA: 16 at 48 kHz (0.33 ms; was 128), 24 at 96 kHz (0.25 ms) */
#define LINK_LEAD         (g_rate96 ? 24u : 16u)
#define RX_LAG            4u     /* producer works this many frames behind the MCU->RP RX DMA */
#define ADC_LAG           4u     /* ... and behind the ADC capture DMA */
#define DAC_TRAIL         (g_rate96 ? 24u : 16u)   /* DAC DMA reads this many frames behind the RX DMA (was 32):
                                  * the producer must route/mix a frame before then, so it may
                                  * stall up to DAC_TRAIL - RX_LAG frames (250 / 208 us) */

extern uint32_t g_tdm_tx[8];
extern uint32_t g_link_tx[LINK_TX_FRAMES * 8];
extern volatile uint32_t g_link_resync;
/* latency margins (SWD-readable): [0] frames routed/mixed after the DAC had read them,
 * [1] link underruns (spi_out reader overtook the producer), [2] smallest link lead seen,
 * [3] largest rx lag seen while producing */
extern volatile uint32_t g_lat_stat[4];
extern uint32_t g_tdm_rx[TDM_RX_FRAMES * 8];

/* Direct monitor for the headphones (slots 6/7): pct = input share 0..100 of an equal-power
 * crossfade between the USB headphone mix and In1 + In2 (clipped). 0 = off. */
#define TDM_MON_OUTS 12                         /* 0..7 DAC Line 1-6 / Phones L/R, 8..11 AES 1-4 */
void tdm_set_mon_out(int k, int pct, int src);  /* pct 0..100, src 0 = In1+In2, 1 = In1, 2 = In2 */
/* crossfade of output k (also for aes.c). Inline, and VCVT saturates at full scale by itself: the former
 * function with two float compares cost ~40 cycles per output channel. */
extern float s_mgu[TDM_MON_OUTS], s_mgi[TDM_MON_OUTS];
extern uint8_t s_msrc[TDM_MON_OUTS];
static inline __attribute__((always_inline)) uint32_t tdm_mon_mix(int k, uint32_t usb, const float *in3)
{
    float v = (float)(int32_t)usb * s_mgu[k] + in3[s_msrc[k]] * s_mgi[k], i;
    uint32_t r;
    __asm ("vcvt.s32.f32 %0, %1" : "=t" (i) : "t" (v));
    __asm ("vmov %0, %1" : "=r" (r) : "t" (i));
    return r & 0xFFFFFF00u;
}

/* DAC routing: slot o (Line 1-6, phones L/R) = USB channel r8[o] (1..8), 0 = silent. */
void tdm_set_polarity(uint32_t mask);   /* bit 0..7 DAC Line 1-6 / Phones L/R, 8..11 AES 1-4 */
void tdm_set_route(const uint8_t *r8);

extern volatile uint32_t g_link_test, g_lt_stat[3];

/* Sample-rate switch: restart TDM8 + spi_out at 48 kHz (0) or 96 kHz (1), re-arm spi_out for 'G' */
void tdm_restart(int r96);
extern volatile uint32_t g_rate96;

void tdm_init(void);
void tdm_spi_prepare(void);
void tdm_spi_start(void);
uint32_t tdm_rx_write_frame(void);       /* frame the MCU -> RP DMA is writing */
void tdm_link_produce(void);             /* main loop: fill the RP -> MCU ring (ADC + loopback) */

#endif
