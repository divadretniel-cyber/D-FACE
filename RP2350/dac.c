/*
 * dac.c - PCM3168A DAC bring-up (final board): TDM8 on DIN1 from PIO0 + I2C setup.
 *
 * Pins: GPIO7 RESET_DAC, GPIO8 DIN2 (unused in single-rate TDM, held low), GPIO9 DIN1,
 *       GPIO10 BCK, GPIO11 LRCK. SCKI 12.288 MHz comes straight from the Si5351.
 * Source (dac_set_source): DAC_SRC_MCU = the 8 TDM slots from the MCU (default), or
 * DAC_SRC_TONE = test signal: 64-frame DMA ring, channel n (1..8) = n x 750 Hz sine at -12 dBFS,
 * so every output can be identified on a scope (Line 1 = 750 Hz ... headphone R = 6 kHz).
 * Mute/attenuate live with tools/si.py --addr 44 (reg 0x44 = MUTDA8..1, 0x48-0x4F = ATDA1..8).
 */
#include <stdio.h>
#include <math.h>
#include "pico/stdlib.h"
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "dac.h"
#include "dac.pio.h"
#include "tdm.h"

#define PIN_RESET_DAC  7
#define PIN_DIN2       8
#define PIN_DIN1       9
#define PIN_BCK_DAC   10    /* +1 = LRCK */

#define TONE_FRAMES   64    /* 48 kHz / 64 = 750 Hz fundamental */
#define TONE_RING_BITS 11   /* 64 frames x 8 slots x 4 bytes = 2048 bytes */

static uint32_t s_tone[TONE_FRAMES * 8] __attribute__((aligned(TONE_FRAMES * 32)));
/* DAC output ring, written by the producer (tdm.c) at the same frame index as g_tdm_rx:
 * 48 kHz = the 8 routed slots, 96 kHz = 4 bit-interleaved DIN1/DIN2 word pairs. */
uint32_t g_dac_ring[TDM_RX_FRAMES * 8] __attribute__((aligned(TDM_RX_FRAMES * 32)));
static i2c_inst_t *s_i2c;
static PIO s_pio = pio2;                   /* pio0 is full (tdm8 + spi_out) */
static uint s_off2;                        /* dac_tdm2 */
static int s_dual;                         /* 96 kHz dual-rate mode */
static uint s_sm;
static int s_dma;

volatile uint32_t g_dac_regs[2];

/* Test aid, written over SWD (MCU console 'W'): bit n-1 = channel n carries the tone,
 * 0 = digital silence (the PCM3168A then sets ZERO[n] in reg 69 -> slot mapping check). */
volatile uint32_t g_dac_chmask = 0xFF;
static uint32_t s_chmask_applied;
/* Tone peak value (24-bit full scale = 0x7FFFFF), SWD-writable. Default 0x200000 = -12 dBFS. */
volatile uint32_t g_dac_amp = 0x200000;
static uint32_t s_amp_applied;

static int wr(uint8_t reg, uint8_t val)
{
    uint8_t b[2] = { reg, val };
    return i2c_write_blocking(s_i2c, PCM3168A_ADDR, b, 2, false) == 2 ? 0 : -1;
}

/* volume (dac_set_att): wanted / written attenuation code per channel, regs 72..79 */
static volatile uint8_t s_att_want[8] = { 255, 255, 255, 255, 255, 255, 0xD7, 0xD7 };
static uint8_t s_att_cur[8];
static int s_dac_ready;

static volatile int s_mute_want;
static int s_mute_cur;
void dac_mute(int on) { s_mute_want = on ? 1 : 0; }

void dac_set_att(uint8_t line, uint8_t hp)
{
    for (int ch = 0; ch < 6; ch++) s_att_want[ch] = line;
    s_att_want[6] = s_att_want[7] = hp;
}

/* EQ gain staging (eq.c): the EQ input of a channel is lowered by its curve's largest boost and
 * the same amount is given back here, in 0.5 dB steps, so the level is unchanged and the EQ can
 * never clip. Capped at 0 dB attenuation (then the level drops a little instead of clipping). */
static volatile uint8_t s_att_mk[8];
void dac_set_makeup(int ch, uint8_t steps) { if (ch >= 0 && ch < 8) s_att_mk[ch] = steps; }

/* per-output level trim (Line 1-6), 0.5 dB steps, signed: applied together with the volume and the
 * make-up in the same attenuator (no DSP, no lost resolution); the total is capped at 0 dB */
static volatile int8_t s_att_trim[8];
void dac_set_trim(int ch, int steps) { if (ch >= 0 && ch < 6) s_att_trim[ch] = (int8_t)(steps < -100 ? -100 : steps > 40 ? 40 : steps); }

static int rd(uint8_t reg)
{
    uint8_t d;
    if (i2c_write_blocking(s_i2c, PCM3168A_ADDR, &reg, 1, true) != 1) return -1;
    if (i2c_read_blocking(s_i2c, PCM3168A_ADDR, &d, 1, false) != 1) return -1;
    return d;
}

static void make_tone(uint32_t mask)
{
    uint32_t a = s_amp_applied > 0x7FFFFFu ? 0x7FFFFFu : s_amp_applied;
    const float amp = (float)a;
    for (int f = 0; f < TONE_FRAMES; f++)
        for (int ch = 0; ch < 8; ch++)
        {
            float x = sinf(6.28318530718f * (float)((ch + 1) * f) / (float)TONE_FRAMES);
            int32_t s = (mask & (1u << ch)) ? (int32_t)lrintf(amp * x) : 0;
            s_tone[f * 8 + ch] = (uint32_t)s << 8;      /* 24-bit left-aligned in the 32-bit slot */
        }
}

static uint s_offset;
static int s_source = DAC_SRC_MCU;

/* (Re)start the DAC TDM stream from frame 0 of the selected source. The DMA must start on a
 * frame boundary with an empty PIO FIFO, else every slot would be shifted for good.
 *   DAC_SRC_MCU : read the TDM RX ring (audio from the MCU) half a ring behind the RX DMA -
 *                 same clock, same frame rate, so this never collides or drifts. No CPU.
 *   DAC_SRC_TONE: the test tone table. */
static void dac_stream_start(void)
{
    pio_sm_set_enabled(s_pio, s_sm, false);
    dma_channel_abort((uint)s_dma);
    pio_sm_clear_fifos(s_pio, s_sm);
    pio_sm_restart(s_pio, s_sm);
    pio_sm_clear_fifos(s_pio, s_sm);
    if (s_dual && s_source == DAC_SRC_MCU)
        dac_any_program_init(s_pio, s_sm, dac_tdm2_program_get_default_config(s_off2), s_off2,
                             dac_tdm2_offset_bitloop, PIN_DIN2, 2, PIN_DIN2, PIN_BCK_DAC, 12.0f, 126);
    else
        dac_any_program_init(s_pio, s_sm, dac_tdm_program_get_default_config(s_offset), s_offset,
                             dac_tdm_offset_bitloop, PIN_DIN1, 1, PIN_DIN2, PIN_BCK_DAC, 12.0f, 254);

    dma_channel_config c = dma_channel_get_default_config((uint)s_dma);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    channel_config_set_dreq(&c, pio_get_dreq(s_pio, s_sm, true));
    const uint32_t *src;
    if (s_source == DAC_SRC_MCU)
    {
        channel_config_set_ring(&c, false, TDM_RX_RING_BITS);
        uint32_t f = (tdm_rx_write_frame() + TDM_RX_FRAMES - DAC_TRAIL) % TDM_RX_FRAMES;   /* trail the RX DMA */
        src = &g_dac_ring[f * 8u];
    }
    else
    {
        channel_config_set_ring(&c, false, TONE_RING_BITS);
        src = s_tone;
    }
    dma_channel_configure((uint)s_dma, &c, &s_pio->txf[s_sm], src, dma_encode_endless_transfer_count(), true);
    busy_wait_us(10);                                   /* TX FIFO full */
    pio_sm_set_enabled(s_pio, s_sm, true);
}

uint32_t __not_in_flash_func(dac_read_frame)(void)
{
    uint32_t a = (uint32_t)(dma_hw->ch[s_dma].read_addr - (uintptr_t)g_dac_ring) / 4u;
    return (a / 8u) % TDM_RX_FRAMES;
}

void dac_set_source(int src)
{
    s_source = src;
    dac_stream_start();
}

static void start_clocks(void)
{
    s_offset = pio_add_program(s_pio, &dac_tdm_program);
    s_off2 = pio_add_program(s_pio, &dac_tdm2_program);
    s_sm = (uint)pio_claim_unused_sm(s_pio, true);
    s_dma = dma_claim_unused_channel(true);
    dac_stream_start();
}

int dac_init(i2c_inst_t *i2c)
{
    int err = 0;
    s_i2c = i2c;
    s_chmask_applied = g_dac_chmask;
    s_amp_applied = g_dac_amp;
    make_tone(s_chmask_applied);
    start_clocks();                     /* SCKI + BCK + LRCK must run before RST goes high */
    busy_wait_us(1000);

    gpio_put(PIN_RESET_DAC, 1);         /* normally already high since boot (RP2350.c: early release) */
    busy_wait_us(2000);                 /* internal reset release: 3846 SCKI = 313 us */

    err |= wr(82, 0x70);                /* PSVAD = 111: ADC1-6 power save (unused, saves ~100 mA) */
    err |= wr(64, 0xC1);                /* MRST/SRST normal, SRDA = 01 single rate (256 fS) */
    err |= wr(65, 0x06);                /* PSMDA 0, slave, FMTDA 0110 = 24-bit I2S-mode TDM */
    err |= wr(78, 0xD7);                /* ATDA7/8 -20 dB: ch 7/8 = headphone amp, protect ears */
    err |= wr(79, 0xD7);
    err |= wr(64, 0x81);                /* SRST = 0: resynchronise with the new format (self-clears) */
    busy_wait_us(1000);

    int r64 = rd(64), r65 = rd(65), r66 = rd(66), r68 = rd(68), r82 = rd(82);
    g_dac_regs[0] = ((uint32_t)(r64 & 0xFF)) | ((uint32_t)(r65 & 0xFF) << 8) |
                    ((uint32_t)(r66 & 0xFF) << 16) | ((uint32_t)(r68 & 0xFF) << 24);
    g_dac_regs[1] = 0xDAC00000u | (uint32_t)(r82 & 0xFF) | ((err ? 1u : 0u) << 8);
    if (r64 < 0 || r65 != 0x06 || r82 != 0x70 || (r64 & 0x03) != 0x01) err = -1;
    for (int ch = 0; ch < 8; ch++) s_att_cur[ch] = ch < 6 ? 255 : 0xD7;   /* reset default / written above */
    s_dac_ready = 1;
    return err;
}

/* Sample-rate switch (after tdm_restart, which restarts the RX DMA): 48 kHz = single rate,
 * one TDM line; 96 kHz = dual rate (SCKI 12.288 MHz = 128 fS), DIN1 + DIN2. BCK stays 12.288 MHz.
 * Always restarts the stream so the DAC trails the new RX DMA position by DAC_TRAIL frames. */
void dac_set_rate(int r96)
{
    int changed = (r96 != s_dual);
    s_dual = r96;
    dac_stream_start();
    if (changed)
    {
        uint8_t srda = r96 ? 0x02 : 0x01;
        wr(64, 0xC0 | srda);            /* MRST/SRST normal, SRDA */
        wr(64, 0x80 | srda);            /* SRST: resynchronise (self-clears, then fade-in) */
        busy_wait_us(1000);
    }
}

void dac_print_status(void)
{
    int r64 = rd(64), r65 = rd(65), r66 = rd(66), r68 = rd(68), r69 = rd(69), r82 = rd(82);
    printf("PCM3168A    : reg64 %02X reg65 %02X reg66 %02X mute %02X zero %02X reg82 %02X%s\n",
           r64 & 0xFF, r65 & 0xFF, r66 & 0xFF, r68 & 0xFF, r69 & 0xFF, r82 & 0xFF,
           (r64 < 0) ? "  (NO ACK)" : "");
}

/* Main-loop hook: rebuild the tone table when g_dac_chmask changes. */
void dac_poll(void)
{
    uint32_t m = g_dac_chmask, a = g_dac_amp;
    if (m != s_chmask_applied || a != s_amp_applied)
    {
        s_chmask_applied = m;
        s_amp_applied = a;
        make_tone(m);
    }
    if (s_dac_ready && s_mute_want != s_mute_cur)
    {
        if (wr(68, s_mute_want ? 0xFF : 0x00) == 0) s_mute_cur = s_mute_want;
        return;
    }
    if (s_dac_ready)                    /* volume: at most one I2C write per main-loop pass */
        for (int ch = 0; ch < 8; ch++)
        {
            int32_t a = s_att_want[ch], w = a < 54 ? a : a + s_att_mk[ch] + s_att_trim[ch];   /* < 54 = mute */
            if (w > 255) w = 255;
            if (a >= 54 && w < 54) w = 54;                   /* -100.5 dB: lowest code that is not mute */
            if (w == s_att_cur[ch]) continue;
            if (wr((uint8_t)(72 + ch), (uint8_t)w) == 0) s_att_cur[ch] = w;
            break;
        }
}
