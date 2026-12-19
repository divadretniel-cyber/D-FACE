/*
 * RP2354 firmware - final board "Audio Interface BIG".
 * Clocks (Si5351 -> XOSC -> 294.912 MHz), DAC (PCM3168A) / ADC (PCM5140) / 4 x AES3 out, TDM link to the
 * CH32H417, DSP (filters, EQ, monitor); control and status over the UART to the MCU until the link starts.
 *
 * GPIO map:
 *   0-3 AES1-4 DI, 7 RESET_DAC, 8 DIN2_DAC, 9 DIN1_DAC, 10 BCK_DAC, 11 LRCK_DAC,
 *   12 SHDNZ_ADC, 13 BCLK_ADC, 14 FSYNC_ADC, 15 SDOUT_ADC (in), 16 SDA, 17 SCL,
 *   19 TDM_BCK, 20 TDM_LRCK, 21 TDM data to MCU, 22 TDM data from MCU,
 *   27 IRQ to MCU (PE5), 28 UART0 TX -> MCU PE2, 29 UART0 RX <- MCU PE3.
 */
#include <stdio.h>
#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/i2c.h"
#include "hardware/gpio.h"
#include "hardware/structs/powman.h"
#include "hardware/structs/xosc.h"
#include "board_clocks.h"
#include "si5351.h"
#include "tdm.h"
#include "dac.h"
#include "adc.h"
#include "aes.h"
#include "dsp.h"
#include "eq.h"
#include "fx.h"

#define PIN_RESET_DAC  7
#define PIN_SHDNZ_ADC  12
#define PIN_SDA        16
#define PIN_SCL        17
#define PIN_IRQ        27

/* Debug aid: one pulse on the IRQ line (GPIO27 -> MCU PE5) per completed
 * start-up step; the MCU console command 'q' counts them. */
static void stage(void)
{
    gpio_put(PIN_IRQ, 1);
    for (volatile int i = 0; i < 300; i++) { }
    gpio_put(PIN_IRQ, 0);
    for (volatile int i = 0; i < 300; i++) { }
}

/* Diagnostics readable over SWD from the MCU console ('m' command, address
 * from the map file / nm): magic, si_rc, si_status, Si5351 regs 0/3/15/16/177/183,
 * XOSC status after the attempt, MS0/PLLA blocks. */
volatile uint32_t g_diag[32];

/* Debug I2C mailbox for the MCU (written over SWD):
 *   g_i2c_req = 0x80000000 | (addr7 << 16) | (reg << 8) | val   -> write
 *   g_i2c_req = 0xC0000000 | (addr7 << 16) | (reg << 8)         -> read
 * The RP executes it, puts 0x100 | data (or 0xEEEE on NACK) in g_i2c_res and clears g_i2c_req. */
volatile uint32_t g_i2c_req, g_i2c_res;
/* Si5351 steering (AES67 media clock, MCU command C): last numerator, result, count (SWD) */
volatile uint32_t g_si_b = 389440u, g_si_n;
volatile int g_si_rc;

static void poll_i2c_mailbox(void)
{
    uint32_t q = g_i2c_req;
    if (!(q & 0x80000000u)) return;
    uint8_t addr = (q >> 16) & 0x7F, reg = (q >> 8) & 0xFF, val = q & 0xFF;
    if (q & 0x40000000u)
    {
        uint8_t d = 0;
        int ok = i2c_write_blocking(i2c0, addr, &reg, 1, true) == 1 &&
                 i2c_read_blocking(i2c0, addr, &d, 1, false) == 1;
        g_i2c_res = ok ? (0x100u | d) : 0xEEEEu;
    }
    else
    {
        uint8_t b[2] = { reg, val };
        g_i2c_res = (i2c_write_blocking(i2c0, addr, b, 2, false) == 2) ? 0x100u : 0xEEEEu;
    }
    g_i2c_req = 0;
}

static void diag_si5351(int si_rc, uint8_t si_status)
{
    static const uint8_t regs[] = { 0, 1, 2, 3, 15, 16, 17, 18, 177, 183, 26, 27, 28, 29, 30, 31, 32, 33, 50, 51, 52, 53, 54, 55, 56, 57 };
    g_diag[0] = 0xD1A90001u;
    g_diag[1] = (uint32_t)si_rc;
    g_diag[2] = si_status;
    for (unsigned i = 0; i < sizeof(regs); i++)
    {
        uint8_t v = 0xEE;
        if (si5351_read(regs[i], &v) != 0) v = 0xEE;
        g_diag[4 + i / 4] |= (uint32_t)v << (8 * (i % 4));
    }
}

/* I2C bus recovery: if the RP was reset in the middle of an I2C transfer (e.g. a firmware update
 * while dac/adc_poll talked to a codec), a slave can still hold SDA low and every later
 * transfer hangs in i2c_write_blocking. Clock SCL (open drain, 2.2 k pull-ups) until SDA is
 * released (max 9 pulses), then send a STOP. Timing by loop: clk_sys is still the ROSC here. */
static void i2c_delay(void) { for (volatile int k = 0; k < 300; k++) __asm volatile("nop"); }

static void i2c_bus_recover(void)
{
    gpio_init(PIN_SDA);
    gpio_init(PIN_SCL);
    gpio_put(PIN_SDA, 0);
    gpio_put(PIN_SCL, 0);
    gpio_set_dir(PIN_SDA, GPIO_IN);              /* released = high via pull-up */
    gpio_set_dir(PIN_SCL, GPIO_IN);
    i2c_delay();
    for (int i = 0; i < 9 && !gpio_get(PIN_SDA); i++)
    {
        gpio_set_dir(PIN_SCL, GPIO_OUT); i2c_delay();      /* SCL low */
        gpio_set_dir(PIN_SCL, GPIO_IN);  i2c_delay();      /* SCL high */
    }
    gpio_set_dir(PIN_SCL, GPIO_OUT); i2c_delay();          /* STOP: SDA low -> high while SCL high */
    gpio_set_dir(PIN_SDA, GPIO_OUT); i2c_delay();
    gpio_set_dir(PIN_SCL, GPIO_IN);  i2c_delay();
    gpio_set_dir(PIN_SDA, GPIO_IN);  i2c_delay();
}

static void out_low(uint pin)
{
    gpio_init(pin);
    gpio_put(pin, 0);
    gpio_set_dir(pin, GPIO_OUT);
}

int main(void)
{
    uint8_t si_status = 0xFF;
    int si_rc;
    bool xo_ok = false;

    /* ROSC clocks were set up in runtime_init_clocks() (clocks.c) */

    /* codecs stay in reset / shutdown, AES drivers idle low, IRQ low */
    for (uint p = 0; p <= 3; p++) out_low(p);           /* AES1-4 idle until aes_init() */
    /* DAC reset released right away (2026-11-17): in reset the PCM3168A holds its outputs at 0 V and
     * jumps to VCOM (2.5 V) when released - a DC step the output stage passes on as a thump (loud on
     * a subwoofer). Released this early, the step happens close to power-up instead of seconds later,
     * when dac_init() used to release it. Allowed by the datasheet: with RST high the internal reset
     * simply waits for SCKI/BCK/LRCK (9.3.6, as at its own power-on reset). */
    gpio_init(PIN_RESET_DAC);
    gpio_put(PIN_RESET_DAC, 1);
    gpio_set_dir(PIN_RESET_DAC, GPIO_OUT);
    out_low(PIN_SHDNZ_ADC);
    out_low(PIN_IRQ);
    stage();                                   /* 1: ROSC clocks + GPIO */

    /* codec I2C bus (2.2 k pull-ups on the board). Slow: clk_sys is the ROSC here. */
    i2c_bus_recover();
    i2c_init(i2c0, 50000);
    gpio_set_function(PIN_SDA, GPIO_FUNC_I2C);
    gpio_set_function(PIN_SCL, GPIO_FUNC_I2C);

    stage();                                   /* 2: I2C up */
    si_rc = si5351_start_12288(i2c0, &si_status);
    if (si_rc == 0) stage();                   /* 3: Si5351 OK */
    diag_si5351(si_rc, si_status);
    if (si_rc == 0)
        xo_ok = clocks_switch_to_xosc();
    if (xo_ok) stage();                        /* 4: XOSC + PLL + clk_sys 147 MHz */
    g_diag[3] = xosc_hw->status;
    clocks_unreset_peripherals();
    stage();                                   /* 5 (or 3 if Si5351 failed): peripherals out of reset */

    if (xo_ok)
        i2c_set_baudrate(i2c0, 400000);

    stdio_init_all();
    stage();                                   /* 6: stdio */
    busy_wait_us(5000);                        /* not sleep_ms: it hangs, its timer alarm IRQ never fires (open TODO) */

    printf("\n\n=== RP2354 D-FACE (Audio Interface BIG) ===\n");
    printf("Si5351      : %s (rc %d, status 0x%02X)\n", si_rc == 0 ? "OK, CLK0 12.288 MHz" : "FAILED", si_rc, si_status);
    printf("XOSC        : %s\n", xo_ok ? "stable on CLK0" : "NOT running - still on ROSC, UART baud is off");
    printf("clk_sys     : %lu kHz (measured)\n", (unsigned long)frequency_count_khz(CLOCKS_FC0_SRC_VALUE_CLK_SYS));
    printf("clk_ref     : %lu kHz (measured)\n", (unsigned long)frequency_count_khz(CLOCKS_FC0_SRC_VALUE_CLK_REF));
    printf("ROSC        : %lu kHz (measured)\n", (unsigned long)frequency_count_khz(CLOCKS_FC0_SRC_VALUE_ROSC_CLKSRC));
    printf("POWMAN VREG : 0x%08lX\n", (unsigned long)powman_hw->vreg);

    if (xo_ok)
    {
        tdm_init();
        printf("TDM8        : running, BCK 12.288 MHz, 48 kHz frames (GPIO19/20 clocks, 22 out, 21 in)\n");
        int dac_rc = dac_init(i2c0);
        g_diag[16] = g_dac_regs[0];
        g_diag[17] = g_dac_regs[1];
        printf("DAC         : %s - TDM8 on DIN1, source = MCU audio (T = test tone)\n",
               dac_rc == 0 ? "PCM3168A configured" : "PCM3168A config FAILED");
        dac_print_status();
        int adc_rc = adc_init(i2c0);
        printf("ADC         : %s (ASI_STS/STS0/STS1 = %06lX, want 44C0E0)\n",
               adc_rc == 0 ? "PCM5140 running, I2S 64 fS, in1+in2 line 20k" : "PCM5140 config FAILED",
               (unsigned long)g_adc_meter[4]);
        aes_init();
        printf("AES3        : 4 outputs on GPIO0-3 (pio2, core 1), 48 kHz professional\n");
    }

    int quiet = 0;      /* set once GPIO28 (UART TX) has become the SPI clock */
    uint32_t n = 0;
    absolute_time_t next = make_timeout_time_ms(1000);
    while (true)
    {
        poll_i2c_mailbox();
        if (xo_ok)
        {
            dac_poll();
            if (!quiet) adc_poll();        /* level statistics for the status print (before the link) */
            tdm_link_produce();
            fx_poll();
        }
        int c = getchar_timeout_us(0);
        /* UI commands from the MCU (hex digits follow the letter):
         *   'V' + 4 = line / headphone attenuation code,  'P' + 4 = monitor mix of one output:
         *   output 0..B, input share 0..100 (2 hex), input 0 = In1+In2 / 1 = In1 / 2 = In2,
         *   'R' + 8 = DAC routing (USB ch per slot, 0 = off), 'A' + 4 = AES1-4 source (0 off, 1-4 pair),
         *   (bit/output order: Line 1-6, Phones L/R, AES 1-4).
         * A non-hex character aborts a command and is then handled as a normal command. */
        static int v_n = -1, v_need;
        static char v_cmd;
        static uint8_t v_d[32];
        if (c >= 0 && v_n >= 0)
        {
            int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
            if (d >= 0)
            {
                v_d[v_n++] = (uint8_t)d;
                if (v_n == v_need)
                {
                    uint8_t b0 = (uint8_t)(v_d[0] << 4 | v_d[1]), b1 = (uint8_t)(v_d[2] << 4 | v_d[3]);
                    if (xo_ok && v_cmd == 'V') { dac_set_att(b0, b1); aes_set_att(b0); }
                    if (xo_ok && v_cmd == 'P')                   /* monitor mix: output, share 0..100, input */
                        tdm_set_mon_out(v_d[0], v_d[1] << 4 | v_d[2], v_d[3]);
                    if (xo_ok && v_cmd == 'R') tdm_set_route(v_d);
                    if (xo_ok && v_cmd == 'A') for (int k = 0; k < 4; k++) aes_set_source(k, v_d[k]);
                    if (xo_ok && v_cmd == 'L') { g_link_test = v_d[0]; dac_mute(v_d[0]); }
                    if (xo_ok && v_cmd == 'Q')                   /* filter set: s, hp idx/slope, lp idx/slope */
                        dsp_set(v_d[0], v_d[1] << 4 | v_d[2], v_d[3], v_d[4] << 4 | v_d[5], v_d[6]);
                    if (xo_ok && v_cmd == 'C')                   /* Si5351 PLLA numerator (AES67 media clock) */
                    {
                        uint32_t b = 0;
                        for (int k = 0; k < 5; k++) b = b << 4 | v_d[k];
                        g_si_b = b;
                        g_si_rc = si5351_set_plla_num(b);
                        g_si_n++;
                    }
                    if (xo_ok && v_cmd == 'F')                   /* sample rate: 0 = 48k, 1 = 96k */
                    {
                        int r96 = v_d[0] ? 1 : 0, changed = (r96 != (int)g_rate96);
                        if (changed) aes_set_rate(r96);          /* AES off 100 ms, new clock, silence */
                        tdm_restart(r96);                        /* always: the MCU re-handshakes */
                        dac_set_rate(r96);
                        if (changed) adc_set_rate(r96);
                        dsp_set_rate(r96);
                        eq_set_rate(r96);
                        fx_set_rate(r96);
                    }
                    /* 'K' + 15: EQ band: set, band, type (0 off 1 peak 2 low shelf 3 high shelf),
                     * freq Hz (4), gain 0.01 dB + 0x8000 (4), Q x 1000 (4) */
                    if (xo_ok && v_cmd == 'K')
                    {
                        uint32_t f = 0, g = 0, q = 0;
                        for (int k = 0; k < 4; k++) { f = f << 4 | v_d[3 + k]; g = g << 4 | v_d[7 + k]; q = q << 4 | v_d[11 + k]; }
                        eq_set_band(v_d[0], v_d[1], v_d[2], (float)f, ((float)g - 32768.0f) / 100.0f, (float)q / 1000.0f);
                    }
                    /* 'J' + 13: EQ set config: set, on, output mask (3), pre-EQ attenuation 0.01 dB + 0x8000
                     * (4), gain-staging make-up 0.01 dB (4) */
                    if (xo_ok && v_cmd == 'J')
                    {
                        uint32_t m = (uint32_t)(v_d[2] << 8 | v_d[3] << 4 | v_d[4]), p = 0, mk = 0;
                        for (int k = 0; k < 4; k++) { p = p << 4 | v_d[5 + k]; mk = mk << 4 | v_d[9 + k]; }
                        eq_set_cfg(v_d[0], v_d[1], m, ((float)p - 32768.0f) / 100.0f, (float)mk / 100.0f);
                    }
                    /* 'X' + 15: input-effect EQ band: input, band, then as 'K' */
                    if (xo_ok && v_cmd == 'X')
                    {
                        uint32_t f = 0, g = 0, q = 0;
                        for (int k = 0; k < 4; k++) { f = f << 4 | v_d[3 + k]; g = g << 4 | v_d[7 + k]; q = q << 4 | v_d[11 + k]; }
                        fx_set_band(v_d[0], v_d[1], v_d[2], (float)f, ((float)g - 32768.0f) / 100.0f, (float)q / 1000.0f);
                    }
                    /* 'W' + 26: input effects: input, flags (FX_F_*), then 4 digits each: low cut Hz, threshold
                     * 0.01 dB + 0x8000, ratio x 100, attack 0.01 ms, release ms, make-up 0.01 dB + 0x8000 */
                    if (xo_ok && v_cmd == 'W')
                    {
                        uint32_t a[6] = { 0 };
                        for (int k = 0; k < 24; k++) a[k / 4] = a[k / 4] << 4 | v_d[2 + k];
                        fx_set_cfg(v_d[0], v_d[1], (float)a[0], ((float)a[1] - 32768.0f) / 100.0f, (float)a[2] / 100.0f,
                                   (float)a[3] / 100.0f, (float)a[4], ((float)a[5] - 32768.0f) / 100.0f);
                    }
                    /* 'Y' + 6: input-effect model: input, compressor type, drive character, drive 0..100 (2),
                     * low cut 18 dB/oct */
                    if (xo_ok && v_cmd == 'Y') fx_set_model(v_d[0], v_d[1], v_d[2], v_d[3] << 4 | v_d[4], v_d[5]);
                    /* 'I' + 3: polarity invert mask (bit 0..7 Line 1-6 / Phones L/R, 8..11 AES 1-4) */
                    if (xo_ok && v_cmd == 'I') tdm_set_polarity((uint32_t)(v_d[0] << 8 | v_d[1] << 4 | v_d[2]));
                    /* 'U' + 3: output level trim: output (0-5 Line 1-6, 6-9 AES 1-4), 0.5 dB steps + 0x80 */
                    if (xo_ok && v_cmd == 'U')
                    {
                        int st = (int)(v_d[1] << 4 | v_d[2]) - 0x80;
                        if (v_d[0] < 6) dac_set_trim(v_d[0], st);
                        else if (v_d[0] < 10) aes_set_trim(v_d[0] - 6, (float)st * 0.5f);
                    }
                    v_n = -1;
                }
                c = -1;
            }
            else v_n = -1;
        }
        if (c == 'V' || c == 'R' || c == 'A' || c == 'L' || c == 'F' || c == 'Q' || c == 'P' || c == 'C' ||
            c == 'K' || c == 'J' || c == 'U' || c == 'I' || c == 'X' || c == 'W' || c == 'Y')
        {
            v_cmd = (char)c;
            v_need = (c == 'V' || c == 'A' || c == 'P') ? 4 : (c == 'R') ? 8 : (c == 'L' || c == 'F') ? 1 : (c == 'Q') ? 7 :
                     (c == 'N') ? 3 : (c == 'C') ? 5 : (c == 'K' || c == 'X') ? 15 : (c == 'W') ? 26 : (c == 'Y') ? 6 : (c == 'J') ? 13 : (c == 'U' || c == 'I') ? 3 : 2;
            v_n = 0;
            c = -1;
        }
        if (c == 'S' && xo_ok && !quiet)
        {
            printf("RP: switching GPIO27/28 to SPI data/clock, UART TX off from now on\n");
            busy_wait_us(5000);   /* sleep_ms hangs here: alarm IRQ never fires (TODO) */
            quiet = 1;
            tdm_spi_prepare();
        }
        else if (c == 'G' && quiet)
            tdm_spi_start();
        else if (c == 'T' && xo_ok && !quiet)
        {
            static int tone;
            tone = !tone;
            dac_set_source(tone ? DAC_SRC_TONE : DAC_SRC_MCU);
            printf("DAC source: %s\n", tone ? "test tone (ch n = n x 750 Hz)" : "MCU (USB playback)");
        }
        else if (c >= 0 && !quiet)
            printf("RP rx: 0x%02X '%c'\n", c, (c >= 32 && c < 127) ? c : '.');
        if (!quiet && time_reached(next))
        {
            next = delayed_by_ms(next, 1000);
            ++n;
            if (xo_ok && (n % 10u) == 0) adc_print_status();
            else if (!xo_ok) printf("RP alive %lu\n", (unsigned long)n);
        }
    }
}
