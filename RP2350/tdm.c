/*
 * tdm.c - TDM8 link RP2354 (clock master) <-> CH32H417 (slave).
 * PIO0 SM0 runs tdm8 (tdm.pio): BCK/FS for both directions. Two endless DMA channels:
 *   TX: g_tdm_tx[8] (ring, one frame) -> PIO TX FIFO   (unused data pin, stays zero - see tdm_init())
 *   RX: PIO RX FIFO -> g_tdm_rx[TDM_RX_FRAMES*8] (ring)  (data from the MCU: SAI Block B)
 * RP -> MCU audio goes over spi_out (tdm.pio) to the MCU's SPI4 slave instead (SAI Block A sync mode gets no
 * clock on this board). The link test ('L1' from the MCU, see below) sends a known pattern in every slot.
 */
#include <stdio.h>
#include <math.h>
#include "pico/stdlib.h"
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "tdm.h"
#include "tdm.pio.h"
#include "adc.h"
#include "aes.h"
#include "dac.h"
#include "dsp.h"
#include "eq.h"
#include "fx.h"
#include "hardware/structs/m33.h"

#define PIN_TDM_BCK   19   /* +1 = FS (GPIO20) */
/* Data directions are swapped vs. the schematic net names (measured 2026-11-11):
 * the CH32H417 SAI only runs full duplex with Block B async (clock pins) as
 * TRANSMITTER and Block A synchronous as RECEIVER - a synchronous TX block never
 * starts. So the RP sends on GPIO22 (net TDM_OUT -> MCU PD6 SAI_SD_A, Block A RX)
 * and receives on GPIO21 (net TDM_IN <- MCU PA13 SAI_SD_B, Block B TX). */
#define PIN_TDM_OUT   22   /* to MCU SAI_SD_A (PD6), Block A RX */
#define PIN_TDM_IN    21   /* from MCU SAI_SD_B (PA13), Block B TX */
#define PIN_SPI_DATA  27   /* net IRQ   -> MCU PE5 = SPI4_MISO (1-line bidi RX) */
#define PIN_SPI_CLK   28   /* net U1_RX -> MCU PE2 = SPI4_SCK (was UART0 TX) */

uint32_t g_tdm_tx[8] __attribute__((aligned(32)));
uint32_t g_tdm_rx[TDM_RX_FRAMES * 8] __attribute__((aligned(TDM_RX_FRAMES * 32)));
/* RP -> MCU audio (read by the spi_out DMA): slot 0/1 = ADC input 1/2, slots 2..7 = loopback
 * of the MCU's playback slots 0..5. Filled by tdm_link_produce() from the main loop. */
uint32_t g_link_tx[LINK_TX_FRAMES * 8] __attribute__((aligned(LINK_TX_FRAMES * 32)));
volatile uint32_t g_link_resync;
volatile uint32_t g_lat_stat[4] = { 0, 0, 0xFFFFFFFFu, 0 };

static int s_dma_tx, s_dma_rx;
static PIO s_pio = pio0;
static uint s_sm, s_sm_spi, s_off_spi, s_off_tdm;
volatile uint32_t g_rate96;            /* current rate: 0 = 48 kHz, 1 = 96 kHz (producer format) */
static uint32_t s_sp8[256];            /* byte -> 16 bits on the even positions (DAC interleave) */
static int s_dma_spi;
static int s_spi_ready;                        /* spi_out DMA configured (s_dma_spi valid) */

#ifndef TDM_CLKDIV
#define TDM_CLKDIV 6.0f            /* clk_sys 294.912 MHz: 12.288 MHz BCK = 48 kHz; 3 = 24.576 MHz (96 kHz) */
#endif

void tdm_init(void)
{
    /* g_tdm_tx stays zero: the tdm8 OUT pin (GPIO22 -> MCU PD6, SAI A) is unused since the
     * RP -> MCU audio goes over spi_out; silence instead of a toggling test pattern */
    for (uint32_t b = 0; b < 256; b++)
    {
        uint32_t w = 0;
        for (int i = 0; i < 8; i++) if (b & (1u << i)) w |= 1u << (2 * i);
        s_sp8[b] = w;
    }
    uint offset = pio_add_program(s_pio, &tdm8_program);
    s_off_tdm = offset;
    s_sm = (uint)pio_claim_unused_sm(s_pio, true);
    tdm8_program_init(s_pio, s_sm, offset, PIN_TDM_BCK, PIN_TDM_OUT, PIN_TDM_IN, TDM_CLKDIV);

    s_off_spi = pio_add_program(s_pio, &spi_out_program);
    s_sm_spi = (uint)pio_claim_unused_sm(s_pio, true);
    spi_out_program_init(s_pio, s_sm_spi, s_off_spi, PIN_SPI_DATA, PIN_SPI_CLK, TDM_CLKDIV);

    s_dma_tx = dma_claim_unused_channel(true);
    dma_channel_config c = dma_channel_get_default_config((uint)s_dma_tx);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    channel_config_set_ring(&c, false, 5);                       /* read ring: 32 bytes = 1 frame */
    channel_config_set_dreq(&c, pio_get_dreq(s_pio, s_sm, true));
    dma_channel_configure((uint)s_dma_tx, &c, &s_pio->txf[s_sm], g_tdm_tx,
                          dma_encode_endless_transfer_count(), false);

    s_dma_rx = dma_claim_unused_channel(true);
    c = dma_channel_get_default_config((uint)s_dma_rx);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, false);
    channel_config_set_write_increment(&c, true);
    channel_config_set_ring(&c, true, TDM_RX_RING_BITS);         /* write ring over g_tdm_rx */
    channel_config_set_dreq(&c, pio_get_dreq(s_pio, s_sm, false));
    dma_channel_configure((uint)s_dma_rx, &c, g_tdm_rx, &s_pio->rxf[s_sm],
                          dma_encode_endless_transfer_count(), false);

    dma_start_channel_mask((1u << s_dma_tx) | (1u << s_dma_rx));
    busy_wait_us(10);                                            /* let the TX FIFO fill */
    pio_sm_set_enabled(s_pio, s_sm, true);
}

/* ---- RP -> MCU data over the MCU's SPI4 (see spi_out in tdm.pio) ---- */

/* Step 1 ('S' from the MCU): take GPIO27/28 from UART/IRQ use, drive both low. */
void tdm_spi_prepare(void)
{
    gpio_init(PIN_SPI_CLK);
    gpio_init(PIN_SPI_DATA);
    pio_gpio_init(s_pio, PIN_SPI_CLK);
    pio_gpio_init(s_pio, PIN_SPI_DATA);
    uint32_t m = (1u << PIN_SPI_CLK) | (1u << PIN_SPI_DATA);
    pio_sm_set_pins_with_mask(s_pio, s_sm_spi, 0, m);
    pio_sm_set_pindirs_with_mask(s_pio, s_sm_spi, m, m);

    s_dma_spi = dma_claim_unused_channel(true);
    dma_channel_config c = dma_channel_get_default_config((uint)s_dma_spi);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    channel_config_set_dreq(&c, pio_get_dreq(s_pio, s_sm_spi, true));
    channel_config_set_ring(&c, false, LINK_TX_RING_BITS);
    dma_channel_configure((uint)s_dma_spi, &c, &s_pio->txf[s_sm_spi], g_link_tx,
                          dma_encode_endless_transfer_count(), true);
    s_spi_ready = 1;
    busy_wait_us(10);   /* FIFO full */
}

/* Step 2 ('G' from the MCU, SPI4 armed): start the SPI clock at the next frame
 * boundary. Wait for one frame IRQ, clear it, enable the SM - it then waits for
 * the next one, so it starts exactly at a frame start. */
void tdm_spi_start(void)
{
    uint32_t t0 = time_us_32();                  /* TDM not running -> give up after 10 ms */
    while (!(s_pio->irq & (1u << 4))) if (time_us_32() - t0 > 10000u) return;
    pio_interrupt_clear(s_pio, 4);
    pio_sm_set_enabled(s_pio, s_sm_spi, true);
}

/* ---- sample-rate switch ('F' from the MCU, whose SAI/SPI4 are stopped): restart the TDM8
 * master and the spi_out stream with a new clock divider (clk_sys 294.912 MHz: 6 = 48 kHz,
 * 3 = 96 kHz). The spi_out SM is re-armed (DMA at g_link_tx[0], SM waiting) for the MCU's
 * next 'G'. ---- */
static uint32_t s_link_w, s_rx_rd, s_adc_rd, s_stat_armed;
static int s_link_started;

void tdm_restart(int r96)
{
    float div = r96 ? 3.0f : 6.0f;                               /* clk_sys 294.912 MHz */
    pio_sm_set_enabled(s_pio, s_sm, false);
    pio_sm_set_enabled(s_pio, s_sm_spi, false);
    dma_channel_abort((uint)s_dma_tx);
    dma_channel_abort((uint)s_dma_rx);
    if (s_spi_ready) dma_channel_abort((uint)s_dma_spi);
    pio_sm_clear_fifos(s_pio, s_sm);
    pio_sm_clear_fifos(s_pio, s_sm_spi);
    pio_sm_restart(s_pio, s_sm);
    pio_sm_restart(s_pio, s_sm_spi);
    pio_sm_set_clkdiv(s_pio, s_sm, div);
    pio_sm_set_clkdiv(s_pio, s_sm_spi, div);
    pio_sm_set_pins_with_mask(s_pio, s_sm, 0, (3u << PIN_TDM_BCK) | (1u << PIN_TDM_OUT));
    pio_sm_exec(s_pio, s_sm, pio_encode_set(pio_y, 6));
    pio_sm_exec(s_pio, s_sm, pio_encode_jmp(s_off_tdm + tdm8_offset_slot_start));
    pio_sm_exec(s_pio, s_sm_spi, pio_encode_jmp(s_off_spi));
    uint32_t mask = (1u << s_dma_tx) | (1u << s_dma_rx);
    dma_channel_set_read_addr((uint)s_dma_tx, g_tdm_tx, false);
    dma_channel_set_trans_count((uint)s_dma_tx, dma_encode_endless_transfer_count(), false);
    dma_channel_set_write_addr((uint)s_dma_rx, g_tdm_rx, false);
    dma_channel_set_trans_count((uint)s_dma_rx, dma_encode_endless_transfer_count(), false);
    if (s_spi_ready)
    {
        pio_sm_set_pins_with_mask(s_pio, s_sm_spi, 0, (1u << PIN_SPI_CLK) | (1u << PIN_SPI_DATA));
        dma_channel_set_read_addr((uint)s_dma_spi, g_link_tx, false);
        dma_channel_set_trans_count((uint)s_dma_spi, dma_encode_endless_transfer_count(), false);
        mask |= 1u << s_dma_spi;
    }
    g_rate96 = (uint32_t)r96;
    dma_start_channel_mask(mask);
    busy_wait_us(10);                                            /* TX FIFOs full */
    pio_interrupt_clear(s_pio, 4);
    s_link_started = 0;                                          /* producer re-centres */
    s_stat_armed = 0;
    pio_sm_set_enabled(s_pio, s_sm, true);
}

/* ---- audio routing ---- */
uint32_t __not_in_flash_func(tdm_rx_write_frame)(void)
{
    uint32_t w = (uint32_t)(dma_hw->ch[s_dma_rx].write_addr - (uintptr_t)g_tdm_rx) / 4u;
    return (w / 8u) % TDM_RX_FRAMES;
}

/* Direct monitor: the phones slots 6/7 of each frame become an equal-power crossfade of the
 * USB headphone signal and the input sum In1 + In2 (clipped at full scale). The producer works
 * RX_LAG frames behind the RX DMA, the DAC reads DAC_TRAIL frames behind it (dac_stream_start).
 * pct = input share 0..100; 0 leaves the MCU audio untouched (bit-exact). */
/* Output routing (moved here from the V5F, which now sends the 8 USB channels unrouted):
 * DAC slot o = USB channel s_route[o] (1..8, 0 = silent), or 9..12 = mono sum (L + R) / 2 of
 * USB pair 1/2, 3/4, 5/6, 7/8 (-6 dB, cannot clip; e.g. a subwoofer feed). The AES outputs take
 * their pairs from the unrouted channels. */
static volatile uint8_t s_route[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };

void tdm_set_route(const uint8_t *r8)
{
    for (int o = 0; o < 8; o++) s_route[o] = r8[o] <= 12 ? r8[o] : 0;
}

/* polarity invert per output (bit 0..7 Line 1-6 / Phones L/R, 8..11 AES 1-4), applied last */
static volatile uint32_t s_pol;
void tdm_set_polarity(uint32_t mask)
{
    s_pol = mask & 0xFFFu;
    aes_set_polarity(mask >> 8);
}

static inline uint32_t __not_in_flash_func(route_one)(const uint32_t *raw, uint8_t rt)
{
    if (rt == 0) return 0;
    if (rt <= 8) return raw[rt - 1];
    const int p = 2 * (rt - 9);                          /* mono: (L + R) / 2, 24-bit words */
    return (uint32_t)(((int32_t)raw[p] >> 1) + ((int32_t)raw[p + 1] >> 1)) & 0xFFFFFF00u;
}

/* Link test ('L1' / 'L0' from the MCU): RP -> MCU slots carry 0x10ABCDE0 + s + 0x10000000 * s,
 * MCU -> RP frames are checked against the MCU pattern 0xC0000000 | s << 24 | f << 8 | 0x3C
 * (f = same for all slots of a frame). Counts in g_lt_stat [good, bad, last bad slot 0]. */
volatile uint32_t g_link_test, g_lt_stat[3];

/* Direct monitor per output k (0..7 DAC Line 1-6 / Phones L/R, 8..11 AES 1-4; MCU command
 * 'P' + output + input share 0..100 (2 hex) + input select): equal-power crossfade of the output's
 * own signal and input src (0 = In 1 + In 2, 1 = In 1, 2 = In 2). 0 % = untouched (bit-exact). */
float s_mgu[TDM_MON_OUTS] = { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 }, s_mgi[TDM_MON_OUTS];   /* used by tdm_mon_mix(), tdm.h */
uint8_t s_msrc[TDM_MON_OUTS];
static volatile uint32_t s_mmask;                   /* bit k: output k mixes */

void tdm_set_mon_out(int k, int pct, int src)
{
    if (k < 0 || k >= TDM_MON_OUTS) return;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    float a = (float)pct * (3.14159265f / 200.0f);
    s_mgu[k] = cosf(a);
    s_mgi[k] = sinf(a);
    s_msrc[k] = (uint8_t)(src >= 0 && src <= 2 ? src : 0);
    if (pct) s_mmask |= 1u << k; else s_mmask &= ~(1u << k);
}

static uint32_t __not_in_flash_func(link_read_frame)(void)   /* frame the spi_out DMA is reading */
{
    if (!s_spi_ready) return 0;
    uint32_t r = (uint32_t)(dma_hw->ch[s_dma_spi].read_addr - (uintptr_t)g_link_tx) / 4u;
    return (r / 8u) % LINK_TX_FRAMES;
}

/* Keep g_link_tx LINK_LEAD frames ahead of its reader. Each produced frame takes the next ADC
 * frame and the next MCU frame, both a fixed lag behind their DMA writers: all streams run from
 * clk_sys at exactly 48 kHz, so these lags stay constant (re-centred if they ever drift off). */
/* core 0 load (read over SWD): cycles spent producing frames, frames, longest frame.
 * DWT cycle counter, clk_sys cycles; budget per frame = 6144 (48 kHz) / 3072 (96 kHz). */
volatile uint32_t g_prod_cyc, g_prod_n, g_prod_max;

void __not_in_flash_func(tdm_link_produce)(void)
{
    static int dwt_on;
    if (!dwt_on)
    {
        m33_hw->demcr |= M33_DEMCR_TRCENA_BITS;
        m33_hw->dwt_ctrl |= M33_DWT_CTRL_CYCCNTENA_BITS;
        dwt_on = 1;
    }
    uint32_t r = link_read_frame();
    uint32_t adc_w = adc_write_frame(), rx_w = tdm_rx_write_frame();
    const uint32_t *adc = adc_ring();

    if (!s_link_started)
    {
        s_link_w = (r + LINK_LEAD) % LINK_TX_FRAMES;
        s_adc_rd = (adc_w + ADC_RING_FRAMES - ADC_LAG) % ADC_RING_FRAMES;
        s_rx_rd = (rx_w + TDM_RX_FRAMES - RX_LAG) % TDM_RX_FRAMES;
        s_link_started = 1;
    }
    else if (s_spi_ready)
    {
        uint32_t lead = (s_link_w + LINK_TX_FRAMES - r) % LINK_TX_FRAMES;
        if (lead > LINK_TX_FRAMES / 2u)                       /* reader overtook the producer */
        {
            g_lat_stat[1]++;
            s_link_w = (r + LINK_LEAD) % LINK_TX_FRAMES;
        }
        else if (s_stat_armed > 48000u && lead < g_lat_stat[2]) g_lat_stat[2] = lead;
    }
    for (int guard = 0; guard < 64 && (s_link_w + LINK_TX_FRAMES - r) % LINK_TX_FRAMES < LINK_LEAD; guard++)
    {
        uint32_t cyc0 = m33_hw->dwt_cyccnt;
        uint32_t adc_lag = (adc_w + ADC_RING_FRAMES - s_adc_rd) % ADC_RING_FRAMES;
        uint32_t rx_lag = (rx_w + TDM_RX_FRAMES - s_rx_rd) % TDM_RX_FRAMES;
        /* rx_lag must stay below the DAC trail, else routing/monitor come too late */
        if (g_link_test) adc_lag = ADC_LAG;                        /* ADC may run at another rate */
        if (adc_lag < 1u || adc_lag > ADC_RING_FRAMES / 2u || rx_lag < 1u || rx_lag >= DAC_TRAIL)
        {
            s_adc_rd = (adc_w + ADC_RING_FRAMES - ADC_LAG) % ADC_RING_FRAMES;
            s_rx_rd = (rx_w + TDM_RX_FRAMES - RX_LAG) % TDM_RX_FRAMES;
            g_link_resync++;
        }
        if (s_spi_ready && s_stat_armed <= 48000u) s_stat_armed++;   /* stats from 1 s after link start */
        else if (s_spi_ready)
        {
            uint32_t lag = (rx_w + TDM_RX_FRAMES - s_rx_rd) % TDM_RX_FRAMES;
            if (lag > g_lat_stat[3]) g_lat_stat[3] = lag;
        }
        if (s_stat_armed > 48000u)
        {
            uint32_t ahead = (s_rx_rd + TDM_RX_FRAMES - dac_read_frame()) % TDM_RX_FRAMES;
            if (ahead > TDM_RX_FRAMES / 2u) g_lat_stat[0]++;      /* DAC already read this frame */
        }
        uint32_t *d = &g_link_tx[s_link_w * 8u];
        d[0] = adc[s_adc_rd * 2u];
        d[1] = adc[s_adc_rd * 2u + 1u];
        const uint32_t *m = &g_tdm_rx[s_rx_rd * 8u];
        uint32_t raw[8];
        for (int k = 0; k < 8; k++) raw[k] = m[k];
        if (g_link_test)
        {
            int ok = 1;
            for (uint32_t k = 0; k < 8; k++)
            {
                if ((raw[k] >> 24) != (0xC0u | k) || (raw[k] & 0xFFu) != 0x3Cu ||
                    ((raw[k] >> 8) & 0xFFFFu) != ((raw[0] >> 8) & 0xFFFFu)) ok = 0;
                d[k] = 0x10000000u * (k + 1u) + 0x00ABCDE0u + k;
                g_dac_ring[s_rx_rd * 8u + k] = 0;
            }
            if (ok) g_lt_stat[0]++; else { g_lt_stat[1]++; g_lt_stat[2] = raw[0]; }
            s_adc_rd = (s_adc_rd + 1u) % ADC_RING_FRAMES;
            s_rx_rd = (s_rx_rd + 1u) % TDM_RX_FRAMES;
            s_link_w = (s_link_w + 1u) % LINK_TX_FRAMES;
            continue;
        }
        uint32_t o[8];
        for (int k = 0; k < 8; k++) o[k] = route_one(raw, s_route[k]);
        uint32_t mm = s_mmask;                                   /* direct monitor: outputs with a mix */
        float in3[3] = { 0.0f, 0.0f, 0.0f };                     /* In 1 + In 2 (full sum), In 1, In 2 */
        const uint32_t fx = g_fx_run, fxcap = g_fx_capture;      /* input effects: monitor only, d[0..1] stay dry */
        if (mm | fx | fxcap)
        {
            in3[1] = (float)(int32_t)adc[s_adc_rd * 2u];
            in3[2] = (float)(int32_t)adc[s_adc_rd * 2u + 1u];
            if (fx) fx_process(&in3[1]);
            in3[0] = in3[1] + in3[2];
        }
        aes_push_frame(raw, mm >> 8, in3);                       /* AES: own source + monitor + filters */
        for (uint32_t m = mm & 0xFFu, k = 0; m; m >>= 1, k++)
            if (m & 1u) o[k] = tdm_mon_mix((int)k, o[k], in3);
        dsp_process_dac(o);                                      /* per-output HP / LP */
        eq_process_dac(o);                                       /* parametric EQ (main / phones) */
        for (uint32_t pm = s_pol & 0xFFu, k = 0; pm; pm >>= 1, k++)      /* polarity invert */
            if (pm & 1u) o[k] = (int32_t)o[k] == INT32_MIN ? 0x7FFFFF00u : (uint32_t)(-(int32_t)o[k]);
        for (int k = 0; k < 6; k++) d[2 + k] = o[k];             /* loopback = Line 1-6 as played */
        if (fxcap)                                               /* capture 7/8 = In 1/2 as monitored */
            for (int k = 0; k < 2; k++)
            {
                float v = in3[1 + k];
                if (v > 2147483392.0f) v = 2147483392.0f;
                if (v < -2147483648.0f) v = -2147483648.0f;
                d[6 + k] = (uint32_t)(int32_t)v & 0xFFFFFF00u;
            }
        if (fx)                                                  /* gain reduction for the web page: spare low */
            for (int k = 0; k < 2; k++)                          /* byte of slots 2/3 (24-bit audio above it) */
                d[2 + k] = (d[2 + k] & 0xFFFFFF00u) | (((fx >> k) & 1u) ? fx_gr(k) : 0u);
        uint32_t *q = &g_dac_ring[s_rx_rd * 8u];
        if (!g_rate96) for (int k = 0; k < 8; k++) q[k] = o[k];
        else
            for (int p = 0; p < 4; p++)                          /* DIN1 = ch p, DIN2 = ch p+4 */
            {
                uint32_t a = o[p], b = o[p + 4];
                q[2 * p]     = ((s_sp8[a >> 24] << 17) | (s_sp8[(a >> 16) & 0xFFu] << 1)) |
                               ((s_sp8[b >> 24] << 16) | s_sp8[(b >> 16) & 0xFFu]);
                q[2 * p + 1] = ((s_sp8[(a >> 8) & 0xFFu] << 17) | (s_sp8[a & 0xFFu] << 1)) |
                               ((s_sp8[(b >> 8) & 0xFFu] << 16) | s_sp8[b & 0xFFu]);
            }
        s_adc_rd = (s_adc_rd + 1u) % ADC_RING_FRAMES;
        s_rx_rd = (s_rx_rd + 1u) % TDM_RX_FRAMES;
        s_link_w = (s_link_w + 1u) % LINK_TX_FRAMES;
        uint32_t dc = m33_hw->dwt_cyccnt - cyc0;
        g_prod_cyc += dc; g_prod_n++;
        if (dc > g_prod_max) g_prod_max = dc;
    }
}
