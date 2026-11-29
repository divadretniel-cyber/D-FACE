/*
 * aes.c - four AES3 (IEC 60958 professional) outputs, see aes.h.
 *
 * Encoder after USB_Test/src/aes3.c (subframe = preamble + 24-bit sample LSB first + V U C P,
 * biphase-mark via nibble lookup tables, level threaded through the stream), extended to four
 * streams that share one PIO SM (aes.pio): each output's 8 chip bytes per subframe are spread
 * into the 4-bit-per-chip words with a lookup table.
 *
 * Data path: tdm_link_produce() (core 0) pushes the 8 raw USB channels of every frame into a
 * ring; core 1's DMA IRQ encodes 48 frames per ping-pong buffer from it. Everything runs from
 * clk_sys (SM clock = clk_sys / 24 = 128 x 48 kHz), so producer and encoder never drift; the
 * ring only absorbs scheduling jitter (read lag ~96 frames = 2 ms).
 */
#include <string.h>
#include <math.h>
#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/irq.h"
#include "hardware/structs/timer.h"
#include "aes.h"
#include "tdm.h"
#include "aes.pio.h"
#include "dsp.h"
#include "eq.h"

#define AES_PIO        pio2
#define AES_PIN_BASE   0
#define AES_OUTS       4
#define FRAMES_PER_BUF 16               /* 0.33 ms per DMA block (was 48) */
#define WORDS_PER_FRAME 16              /* 2 subframes x 64 chips / 8 chips per word */
#define RING_FRAMES    256u
#define RING_LAG       32u              /* target read lag behind the producer (was 96) */
#define CLKDIV         48               /* 294.912 MHz / (128 x 48 kHz) */

volatile uint32_t g_aes_stat[4];
volatile uint32_t g_aes_tmax, g_aes_tsum, g_aes_tcnt;           /* longest block encode, us (budget: 333 us at 48k, 167 us at 96k) */        /* [0] FIFO stalls, [1] underruns, [2] resyncs, [3] blocks */

/* ---------------- producer -> encoder ring (core 0 writes, core 1 reads) ---------------- */
static int32_t s_ring[RING_FRAMES][AES_OUTS * 2];
static volatile uint32_t s_ring_w;       /* frames written (free-running counter) */
static uint32_t s_ring_r;
static int s_ring_synced;

static volatile uint8_t s_src[AES_OUTS];
static volatile float s_gain_target = 1.0f;
static float s_gain = 1.0f;

/* Output state (the encoder runs on core 1, aes_set_rate on core 0):
 *   AES_RUN     normal; an output without a source still carries valid AES (dithered silence),
 *               so receivers lock once at power-up and stay locked
 *   AES_IDLE    all lines held low (no AES): receivers lose lock and mute (rate switch)
 *   AES_SILENCE valid silence for s_silence_blocks, then audio with a 10 ms fade-in */
enum { AES_RUN, AES_IDLE, AES_SILENCE };
static volatile int s_mode = AES_SILENCE;
static volatile uint32_t s_silence_blocks = 300;           /* ~100 ms at 48 kHz after power-up */
static float s_fade = 0.0f;
static volatile float s_fade_step = 1.0f / 480.0f;          /* 10 ms at 48 kHz (per frame) */

void aes_set_source(int out, int pair)
{
    if (out < 0 || out >= AES_OUTS) return;
    s_src[out] = (uint8_t)((pair >= 1 && pair <= 4) ? pair : 0);
}

/* per-output gain after the volume: EQ gain staging (eq.c) x level trim; the total gain is capped at 1 */
static volatile float s_mk[AES_OUTS] = { 1.0f, 1.0f, 1.0f, 1.0f };
static volatile float s_eqmk[AES_OUTS] = { 1.0f, 1.0f, 1.0f, 1.0f }, s_trim[AES_OUTS] = { 1.0f, 1.0f, 1.0f, 1.0f };
void aes_set_makeup(int out, float gain)
{
    if (out < 0 || out >= AES_OUTS) return;
    s_eqmk[out] = gain < 1.0f ? 1.0f : gain;
    s_mk[out] = s_eqmk[out] * s_trim[out];
}
static volatile uint32_t s_pol;                           /* bit k: AES k polarity inverted */
void aes_set_polarity(uint32_t mask) { s_pol = mask & 0xFu; }

/* per-output level trim (dB), multiplied in with the volume and the EQ make-up (total <= 1) */
void aes_set_trim(int out, float db)
{
    if (out < 0 || out >= AES_OUTS) return;
    s_trim[out] = powf(10.0f, (db < -50.0f ? -50.0f : db > 20.0f ? 20.0f : db) / 20.0f);
    s_mk[out] = s_eqmk[out] * s_trim[out];
}

void aes_set_att(uint8_t code)
{
    s_gain_target = (code < 54) ? 0.0f : (code >= 255) ? 1.0f : powf(10.0f, ((float)code - 255.0f) / 40.0f);
}

void __not_in_flash_func(aes_push_frame)(const uint32_t *usb8, uint32_t mon_mask4, const float *mon_in3)
{
    uint32_t w = s_ring_w;
    int32_t *d = s_ring[w % RING_FRAMES];
    for (int k = 0; k < AES_OUTS; k++)
    {
        uint8_t p = s_src[k];
        uint32_t l = p ? usb8[2 * p - 2] : 0u, r = p ? usb8[2 * p - 1] : 0u;
        if ((mon_mask4 >> k) & 1u) { l = tdm_mon_mix(8 + k, l, mon_in3); r = tdm_mon_mix(8 + k, r, mon_in3); }
        d[2 * k]     = (int32_t)l;
        d[2 * k + 1] = (int32_t)r;
    }
    dsp_process_aes(d);                                      /* per-output HP / LP (core 0) */
    eq_process_aes(d);                                       /* parametric EQ (main set) */
    __dmb();
    s_ring_w = w + 1u;
}

/* ---------------- biphase-mark tables (as USB_Test aes3.c) ---------------- */
static uint8_t s_nib[2][16];             /* [start level][nibble] -> 8 chips, first chip = bit 7 */
static uint8_t PREAMBLE[3][2] = { { 0xE8, 0x17 }, { 0xE2, 0x1D }, { 0xE4, 0x1B } };   /* Z X Y */
enum { PRE_Z, PRE_X, PRE_Y };
static uint32_t s_spread[256];           /* chip byte -> word with chip c at bit 28 - 4c */

/* channel status: professional, no emphasis, 48 kHz | stereo | 24-bit; byte 23 = CRC-8 */
static uint8_t s_cs[24] = { 0x85, 0x02, 0x2C };

static void build_tables(void)
{
    for (int lvl = 0; lvl < 2; lvl++)
        for (int n = 0; n < 16; n++)
        {
            int level = lvl;
            uint8_t out = 0;
            for (int b = 0; b < 4; b++)
            {
                level ^= 1;                                  /* transition at cell start */
                out = (uint8_t)((out << 1) | level);
                if ((n >> b) & 1) level ^= 1;                /* mid-cell transition for a 1 */
                out = (uint8_t)((out << 1) | level);
            }
            s_nib[lvl][n] = out;
        }
    for (int b = 0; b < 256; b++)
    {
        uint32_t w = 0;
        for (int c = 0; c < 8; c++)
            if (b & (0x80 >> c)) w |= 1u << (28 - 4 * c);
        s_spread[b] = w;
    }
    uint8_t crc = 0xFF;
    for (int i = 0; i < 23; i++)
    {
        crc ^= s_cs[i];
        for (int b = 0; b < 8; b++) crc = (crc & 1) ? (uint8_t)((crc >> 1) ^ 0xB8) : (uint8_t)(crc >> 1);
    }
    s_cs[23] = crc;
}

/* ---------------- encoder (core 1) ---------------- */
static uint8_t s_level[AES_OUTS];
static uint16_t s_block_pos;             /* 0..191, shared by all outputs */
static uint32_t s_dither = 0x2545F491u;

static inline int32_t dither_zero(int32_t x)   /* never send exact zero (USB_Test: DIR9001 lock) */
{
    if (x != 0) return x;
    uint32_t s = s_dither;
    s ^= s << 13; s ^= s >> 17; s ^= s << 5;
    s_dither = s;
    return (s & 0x100) ? 1 : -1;
}

static inline void encode_subframe(uint8_t *b, uint8_t *level, int32_t s24, int pre, uint32_t c_bit)
{
    uint8_t lv = *level;
    b[0] = PREAMBLE[pre][lv];
    lv = b[0] & 1u;
    uint32_t field = (uint32_t)s24 & 0x00FFFFFFu;
    for (int i = 0; i < 6; i++)
    {
        b[1 + i] = s_nib[lv][(field >> (i * 4)) & 0xFu];
        lv = b[1 + i] & 1u;
    }
    uint32_t x = field ^ c_bit;                              /* even parity over slots 4..30 */
    x ^= x >> 16; x ^= x >> 8; x ^= x >> 4;
    uint32_t p_bit = (0x6996u >> (x & 0xFu)) & 1u;
    b[7] = s_nib[lv][(p_bit << 3) | (c_bit << 2)];                               /* V = U = 0 */
    *level = b[7] & 1u;
}

static void __not_in_flash_func(encode_block)(uint32_t *out)
{
    int mode = s_mode;
    if (mode == AES_IDLE)                                     /* line low, ring ignored */
    {
        memset(out, 0, FRAMES_PER_BUF * WORDS_PER_FRAME * 4);
        s_ring_synced = 0;
        s_fade = 0.0f;
        g_aes_stat[3]++;
        return;
    }
    if (mode == AES_SILENCE)
    {
        if (s_silence_blocks) s_silence_blocks--;
        if (!s_silence_blocks) { s_mode = AES_RUN; s_ring_synced = 0; }   /* audio after a refill */
        s_ring_r = s_ring_w;                                  /* not reading: follow the producer */
    }
    uint32_t avail = s_ring_w - s_ring_r;
    if (avail > RING_FRAMES - FRAMES_PER_BUF)                /* fell too far behind: jump to the lag */
    {
        g_aes_stat[2]++;
        s_ring_r = s_ring_w - RING_LAG;
        avail = RING_LAG;
    }
    /* (re)start: send silence without consuming until RING_LAG frames are buffered, so the
     * read lag has margin for the producer's bursty main loop */
    int wait = 0;
    if (!s_ring_synced) { if (avail >= RING_LAG) s_ring_synced = 1; else wait = 1; }
    if (wait || mode == AES_SILENCE) avail = 0, wait = 1;
    memset(out, 0, FRAMES_PER_BUF * WORDS_PER_FRAME * 4);
    uint8_t src[AES_OUTS];
    for (int k = 0; k < AES_OUTS; k++) src[k] = s_src[k];
    const uint32_t pol = s_pol;
    float gt = s_gain_target;

    for (uint32_t f = 0; f < FRAMES_PER_BUF; f++, out += WORDS_PER_FRAME)
    {
        const int32_t *in = 0;
        if (avail > 0) { in = s_ring[s_ring_r % RING_FRAMES]; s_ring_r++; avail--; }
        else if (!wait) { g_aes_stat[1]++; s_ring_synced = 0; }   /* underrun: silence, refill */

        float g = s_gain;                                    /* ~5 ms ramp, snaps to target */
        if (g != gt) { g += (gt - g) * 0.005f; if (fabsf(gt - g) < 1e-6f) g = gt; s_gain = g; }
        if (in && s_fade < 1.0f) { s_fade += s_fade_step; if (s_fade > 1.0f) s_fade = 1.0f; }
        g *= s_fade;                                         /* fade-in after silence / start */

        uint32_t c_bit = (s_cs[s_block_pos >> 3] >> (s_block_pos & 7)) & 1u;
        int pre_a = (s_block_pos == 0) ? PRE_Z : PRE_X;
        for (int k = 0; k < AES_OUTS; k++)
        {
            int32_t l = (in && src[k]) ? in[2 * k] >> 8 : 0, r = (in && src[k]) ? in[2 * k + 1] >> 8 : 0;
            if ((pol >> k) & 1u)                                     /* polarity invert (24-bit) */
            { l = l == -8388608 ? 8388607 : -l; r = r == -8388608 ? 8388607 : -r; }
            float gk = g * s_mk[k];
            if (gk > 1.0f) gk = 1.0f;                            /* volume + EQ make-up, never above unity */
            if (gk != 1.0f) { l = (int32_t)((float)l * gk); r = (int32_t)((float)r * gk); }
            uint8_t b[16];
            encode_subframe(b, &s_level[k], dither_zero(l), pre_a, c_bit);
            encode_subframe(b + 8, &s_level[k], dither_zero(r), PRE_Y, c_bit);
            for (int j = 0; j < WORDS_PER_FRAME; j++) out[j] |= s_spread[b[j]] << k;
        }
        if (++s_block_pos >= 192) s_block_pos = 0;
    }
    g_aes_stat[3]++;
}

/* ---------------- PIO / DMA on core 1 ---------------- */
/* Two DMA channels chained to each other (A -> B -> A ...): the hardware switches buffers with
 * no gap, so the 8-word PIO FIFO (5 us at 96 kHz) never runs dry while the IRQ is entered.
 * The IRQ of a finished channel only re-arms its read address and encodes its buffer, which
 * has a whole block (16 frames = 167 us at 96 kHz) until the chain comes back to it. */
static uint32_t s_buf[2][FRAMES_PER_BUF * WORDS_PER_FRAME];
static int s_dma[2];
static uint s_sm;

static void __isr __not_in_flash_func(aes_dma_irq)(void)
{
    for (int k = 0; k < 2; k++)
    {
        uint32_t bit = 1u << s_dma[k];
        if (!(dma_hw->ints1 & bit)) continue;
        dma_hw->ints1 = bit;
        dma_channel_set_read_addr((uint)s_dma[k], s_buf[k], false);   /* re-arm, no trigger */
        uint32_t t0 = timer_hw->timerawl;
        encode_block(s_buf[k]);
        uint32_t dt = timer_hw->timerawl - t0;
        if (dt > g_aes_tmax) g_aes_tmax = dt;
        g_aes_tsum += dt; g_aes_tcnt++;
    }
    if (AES_PIO->fdebug & (1u << (PIO_FDEBUG_TXSTALL_LSB + s_sm)))
    {
        AES_PIO->fdebug = 1u << (PIO_FDEBUG_TXSTALL_LSB + s_sm);
        g_aes_stat[0]++;
    }
}

static void core1_main(void)
{
    uint offset = pio_add_program(AES_PIO, &aes_tx4_program);
    s_sm = (uint)pio_claim_unused_sm(AES_PIO, true);
    aes_tx4_program_init(AES_PIO, s_sm, offset, AES_PIN_BASE);
    pio_sm_set_clkdiv_int_frac(AES_PIO, s_sm, CLKDIV, 0);

    memset(s_buf, 0, sizeof(s_buf));                         /* outputs start off: all low */
    s_dma[0] = dma_claim_unused_channel(true);
    s_dma[1] = dma_claim_unused_channel(true);
    for (int k = 0; k < 2; k++)
    {
        dma_channel_config c = dma_channel_get_default_config((uint)s_dma[k]);
        channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
        channel_config_set_read_increment(&c, true);
        channel_config_set_write_increment(&c, false);
        channel_config_set_dreq(&c, pio_get_dreq(AES_PIO, s_sm, true));
        channel_config_set_chain_to(&c, (uint)s_dma[k ^ 1]);
        dma_channel_configure((uint)s_dma[k], &c, &AES_PIO->txf[s_sm], s_buf[k],
                              FRAMES_PER_BUF * WORDS_PER_FRAME, false);
        dma_channel_set_irq1_enabled((uint)s_dma[k], true);
    }
    irq_set_exclusive_handler(DMA_IRQ_1, aes_dma_irq);
    irq_set_enabled(DMA_IRQ_1, true);

    dma_channel_start((uint)s_dma[0]);
    pio_sm_set_enabled(AES_PIO, s_sm, true);
    while (true) __wfi();
}

/* 48 kHz: clk_sys / 24 = 6.144 MHz chip rate, channel status fs = 48 kHz.
 * 96 kHz: clk_sys / 12 = 12.288 MHz; channel status fs "not indicated" (receivers take the rate
 * from the stream). The status block is rebuilt in place; at most one block carries a mix. */
/* Called on core 0 BEFORE the rest of the rate switch: ~100 ms of no signal (receivers mute),
 * then the new clock with ~100 ms of valid silence (receivers lock on clean data), then the
 * audio fades in over 10 ms. Blocks core 0 for the idle time (the link is stopped anyway). */
void aes_set_rate(int r96)
{
    s_mode = AES_IDLE;
    busy_wait_us(100000);
    s_fade_step = r96 ? 1.0f / 960.0f : 1.0f / 480.0f;
    s_silence_blocks = r96 ? 600u : 300u;                    /* 100 ms of 16-frame blocks */
    pio_sm_set_clkdiv_int_frac(AES_PIO, s_sm, r96 ? CLKDIV / 2 : CLKDIV, 0);
    s_cs[0] = r96 ? 0x05 : 0x85;
    uint8_t crc = 0xFF;
    for (int i = 0; i < 23; i++)
    {
        crc ^= s_cs[i];
        for (int b = 0; b < 8; b++) crc = (crc & 1) ? (uint8_t)((crc >> 1) ^ 0xB8) : (uint8_t)(crc >> 1);
    }
    s_cs[23] = crc;
    s_ring_synced = 0;                                   /* refill the lag at the new rate */
    s_mode = AES_SILENCE;
}

void aes_init(void)
{
    build_tables();
    multicore_launch_core1(core1_main);
}
