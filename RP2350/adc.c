/*
 * adc.c - PCM5140-Q1 bring-up (final board, input board): I2S capture on pio1 + level meter.
 *
 * Pins: GPIO12 SHDNZ, GPIO13 BCLK, GPIO14 FSYNC (LRCK), GPIO15 SDOUT. No MCLK: the ADC runs
 * from BCLK in target (slave) mode with auto clock configuration.
 * Channels: ADC ch1 = IN1 = ADC_In_1 = NJW1195 output B = jack 1 (J4),
 *           ADC ch2 = IN2 = ADC_In_2 = NJW1195 output A = jack 2 (J2).
 */
#include <stdio.h>
#include <math.h>
#include "pico/stdlib.h"
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "adc.h"
#include "adc.pio.h"

#define PIN_SHDNZ   12
#define PIN_BCLK    13      /* +1 = FSYNC */
#define PIN_SDOUT   15

#define RING_WORDS  8192    /* 4096 frames x 2 channels = 85 ms (survives blocking printf) */
#define RING_BITS   15      /* 32 KB */

static int32_t s_ring[RING_WORDS] __attribute__((aligned(RING_WORDS * 4)));
static i2c_inst_t *s_i2c;
static PIO s_pio = pio1;
static uint s_sm, s_off;
static int s_dma;
static uint32_t s_rd;                       /* next word index to process */
static double s_sum[2];
static int32_t s_peak[2];
static uint32_t s_n;

volatile int32_t g_adc_meter[5];

static int wr(uint8_t reg, uint8_t val)
{
    uint8_t b[2] = { reg, val };
    return i2c_write_blocking(s_i2c, PCM5140_ADDR, b, 2, false) == 2 ? 0 : -1;
}

static int rd(uint8_t reg)
{
    uint8_t d;
    if (i2c_write_blocking(s_i2c, PCM5140_ADDR, &reg, 1, true) != 1) return -1;
    if (i2c_read_blocking(s_i2c, PCM5140_ADDR, &d, 1, false) != 1) return -1;
    return d;
}

static void start_clocks(void)
{
    s_off = pio_add_program(s_pio, &adc_i2s_program);
    s_sm = (uint)pio_claim_unused_sm(s_pio, true);
    adc_i2s_program_init(s_pio, s_sm, s_off, PIN_BCLK, PIN_SDOUT, 48.0f);   /* 294.912 MHz / 96 = 3.072 MHz */

    s_dma = dma_claim_unused_channel(true);
    dma_channel_config c = dma_channel_get_default_config((uint)s_dma);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, false);
    channel_config_set_write_increment(&c, true);
    channel_config_set_ring(&c, true, RING_BITS);
    channel_config_set_dreq(&c, pio_get_dreq(s_pio, s_sm, false));
    dma_channel_configure((uint)s_dma, &c, s_ring, &s_pio->rxf[s_sm],
                          dma_encode_endless_transfer_count(), true);
    pio_sm_set_enabled(s_pio, s_sm, true);
}

int adc_init(i2c_inst_t *i2c)
{
    int err = 0;
    s_i2c = i2c;
    start_clocks();
    busy_wait_us(1000);

    gpio_put(PIN_SHDNZ, 1);
    busy_wait_us(2000);                 /* internal wake-up after SHDNZ, >= 1 ms */

    err |= wr(0x00, 0x00);              /* page 0 */
    err |= wr(0x02, 0x81);              /* SLEEP_CFG: AREG from the internal regulator (AVDD 3.3 V), wake */
    busy_wait_us(2000);                 /* >= 1 ms after leaving sleep */
    err |= wr(0x05, 0x35);              /* SHDN_CFG: INCAP_QCHG 50 ms (10 uF input caps), defaults otherwise */
    err |= wr(0x07, 0x70);              /* ASI_CFG0: I2S, 32-bit words */
    err |= wr(0x0B, 0x00);              /* ASI_CH1: left slot 0 */
    err |= wr(0x0C, 0x20);              /* ASI_CH2: right slot 0 */
    err |= wr(0x3C, 0x09);              /* CH1_CFG0: mic-type input (DRE needs it), differential, AC-coupled, 20 kOhm, DRE on:
                                           noise floor -107.6 -> -114.3 dBFS (2026-11-21); scaling same as line type */
    err |= wr(0x41, 0x09);              /* CH2_CFG0: same */
    err |= wr(0x73, 0xC0);              /* IN_CH_EN: ch1, ch2 */
    err |= wr(0x74, 0xC0);              /* ASI_OUT_CH_EN: ch1, ch2 */
    err |= wr(0x75, 0x60);              /* PWR_CFG: ADC + PLL power up, MICBIAS off */
    busy_wait_us(100000);               /* quick-charge + PLL lock + filter settle */

    int asi = rd(0x15), sts0 = rd(0x76), sts1 = rd(0x77);
    g_adc_meter[4] = (int32_t)(((uint32_t)(asi & 0xFF) << 16) | ((uint32_t)(sts0 & 0xFF) << 8) | (uint32_t)(sts1 & 0xFF));
    s_rd = 0;
    if (err || asi != 0x44 || (sts0 & 0xC0) != 0xC0 || (sts1 & 0xE0) != 0xE0) return -1;
    return 0;
}

/* Sample-rate switch: BCLK 64 fS = clk_sys / 24 (48 kHz) or / 12 (96 kHz). The PCM5140 runs
 * from BCLK with auto clock detection; it is powered down while its clocks change. */
void adc_set_rate(int r96)
{
    wr(0x75, 0x00);                                     /* PWR_CFG: ADC + PLL off */
    pio_sm_set_enabled(s_pio, s_sm, false);
    dma_channel_abort((uint)s_dma);
    pio_sm_clear_fifos(s_pio, s_sm);
    pio_sm_restart(s_pio, s_sm);
    adc_i2s_program_init(s_pio, s_sm, s_off, PIN_BCLK, PIN_SDOUT, r96 ? 24.0f : 48.0f);
    dma_channel_set_write_addr((uint)s_dma, s_ring, false);
    dma_channel_set_trans_count((uint)s_dma, dma_encode_endless_transfer_count(), true);
    s_rd = 0;
    pio_sm_set_enabled(s_pio, s_sm, true);
    busy_wait_us(2000);
    wr(0x75, 0x60);                                     /* ADC + PLL on (re-detects the rate) */
}

void adc_poll(void)
{
    uint32_t wr_idx = (uint32_t)(dma_hw->ch[s_dma].write_addr - (uintptr_t)s_ring) / 4u;
    wr_idx &= ~1u;                                          /* whole frames only */
    while (s_rd != wr_idx)
    {
        for (int ch = 0; ch < 2; ch++)
        {
            int32_t v = s_ring[s_rd + (uint32_t)ch] >> 8;  /* 24-bit */
            int32_t a = v < 0 ? -v : v;
            if (a > s_peak[ch]) s_peak[ch] = a;
            s_sum[ch] += (double)v * (double)v;
        }
        s_n++;
        s_rd = (s_rd + 2u) % RING_WORDS;
    }
}

static int32_t db10(double lin)                             /* 0.1 dBFS, full scale = 2^23 */
{
    if (lin < 1.0) return -1440;
    return (int32_t)lrint(200.0 * log10(lin / 8388608.0));
}

void adc_print_status(void)
{
    adc_poll();
    for (int ch = 0; ch < 2; ch++)
    {
        g_adc_meter[ch * 2] = db10((double)s_peak[ch]);
        g_adc_meter[ch * 2 + 1] = s_n ? db10(sqrt(s_sum[ch] / (double)s_n) * 1.41421356) : -1440;   /* rms re. sine FS */
    }
    int asi = rd(0x15), sts0 = rd(0x76), sts1 = rd(0x77);
    g_adc_meter[4] = (int32_t)(((uint32_t)(asi & 0xFF) << 16) | ((uint32_t)(sts0 & 0xFF) << 8) | (uint32_t)(sts1 & 0xFF));
    printf("ADC in1: peak %6.1f rms %6.1f dBFS | in2: peak %6.1f rms %6.1f dBFS | ASI_STS %02X STS0 %02X STS1 %02X (%lu frames)\n",
           g_adc_meter[0] / 10.0, g_adc_meter[1] / 10.0, g_adc_meter[2] / 10.0, g_adc_meter[3] / 10.0,
           asi & 0xFF, sts0 & 0xFF, sts1 & 0xFF, (unsigned long)s_n);
    s_peak[0] = s_peak[1] = 0;
    s_sum[0] = s_sum[1] = 0;
    s_n = 0;
}

/* Peak |sample| (24-bit) per channel since the last call; restarts the accumulator. */

const uint32_t *adc_ring(void) { return (const uint32_t *)s_ring; }

uint32_t adc_write_frame(void)
{
    uint32_t w = (uint32_t)(dma_hw->ch[s_dma].write_addr - (uintptr_t)s_ring) / 4u;
    return (w / 2u) % ADC_RING_FRAMES;
}
