/*
 * si5351.c - Si5351A-B (U178, I2C 0x60 on the codec bus GPIO16/17) media clock.
 *
 * 25 MHz crystal (CL 8 pF -> internal load setting reg 183 = 0x92).
 * PLLA VCO 884.736 MHz = 25 MHz x (35 + 389440/1000000)  (exact; c = 10^6 gives
 * 25 Hz VCO steps = 28 ppb for later AES67 steering via the numerator only).
 * MultiSynth integer /72 -> 12.288 MHz -> RP XIN and PCM3168A SCKI.
 *
 * BOARD FINDING (2026-11-11): the U178 pin wired as "CLK0" (pin 10, net to R289/R290)
 * is driven by the chip's internal OUTPUT 1 (register 3 bit 1, CLK1 control reg 17,
 * MultiSynth1 regs 50-57), not output 0 as the 16-QFN pin table says. Verified by
 * enabling the eight output-enable bits one at a time and checking the RP XOSC.
 * So the media clock uses MS1 / CLK1; all other outputs are powered down.
 */
#include "si5351.h"

#define SI_ADDR 0x60

static i2c_inst_t *s_i2c;

static int wr(uint8_t reg, uint8_t val)
{
    uint8_t b[2] = { reg, val };
    return i2c_write_blocking(s_i2c, SI_ADDR, b, 2, false) == 2 ? 0 : -1;
}

static int wr_block(uint8_t reg, const uint8_t *v, int n)
{
    uint8_t b[9];
    b[0] = reg;
    for (int i = 0; i < n; i++) b[1 + i] = v[i];
    return i2c_write_blocking(s_i2c, SI_ADDR, b, n + 1, false) == n + 1 ? 0 : -1;
}

int si5351_read(uint8_t reg, uint8_t *val)
{
    if (i2c_write_blocking(s_i2c, SI_ADDR, &reg, 1, true) != 1) return -1;
    return i2c_read_blocking(s_i2c, SI_ADDR, val, 1, false) == 1 ? 0 : -1;
}

/* MultiSynth / PLL parameter block (8 registers) for a + b/c */
static void ms_params(uint32_t a, uint32_t b, uint32_t c, uint8_t r_div_bits, uint8_t out[8])
{
    uint32_t f  = (128u * b) / c;
    uint32_t p1 = 128u * a + f - 512u;
    uint32_t p2 = 128u * b - c * f;
    uint32_t p3 = c;
    out[0] = (uint8_t)(p3 >> 8);
    out[1] = (uint8_t)p3;
    out[2] = (uint8_t)(r_div_bits | ((p1 >> 16) & 0x03));
    out[3] = (uint8_t)(p1 >> 8);
    out[4] = (uint8_t)p1;
    out[5] = (uint8_t)(((p3 >> 12) & 0xF0) | ((p2 >> 16) & 0x0F));
    out[6] = (uint8_t)(p2 >> 8);
    out[7] = (uint8_t)p2;
}

int si5351_start_12288(i2c_inst_t *i2c, uint8_t *status_out)
{
    uint8_t blk[8], st = 0xFF;
    s_i2c = i2c;

    /* wait for the device to finish its own init (SYS_INIT) */
    for (int i = 0; i < 100; i++)
    {
        if (si5351_read(0, &st) == 0 && !(st & 0x80)) break;
        busy_wait_ms(2);
    }
    if (st == 0xFF && si5351_read(0, &st) != 0) return -1;   /* no ACK */

    if (wr(3, 0xFF)) return -2;                 /* all outputs disabled */
    for (uint8_t r = 16; r <= 23; r++) wr(r, 0x80);   /* all drivers powered down */
    wr(183, 0x92);                              /* crystal load 8 pF */
    wr(15, 0x00);                               /* PLLA/PLLB from XTAL */
    wr(149, 0x00);                              /* spread spectrum off */

    ms_params(35, 389440, 1000000, 0, blk);     /* PLLA = 884.736 MHz */
    if (wr_block(26, blk, 8)) return -3;
    ms_params(72, 0, 1, 0x00, blk);             /* MS1 /72, R1 /1 */
    if (wr_block(50, blk, 8)) return -4;

    wr(177, 0xA0);                              /* reset PLLA and PLLB */
    busy_wait_ms(10);
    wr(17, 0x4F);                               /* CLK1: on, MS1_INT, PLLA, MS1, 8 mA */
    wr(187, 0x00);                              /* no fanout needed */
    wr(3, 0xFD);                                /* enable output 1 only (board "CLK0" net) */

    for (int i = 0; i < 100; i++)
    {
        if (si5351_read(0, &st) == 0 && !(st & 0xA0)) break;  /* SYS_INIT and LOL_A clear */
        busy_wait_ms(2);
    }
    if (status_out) *status_out = st;
    return (st & 0xA0) ? -5 : 0;
}

/* AES67 media clock steering: new PLLA numerator b (a = 35, c = 10^6; nominal 389440,
 * one step = 25 Hz VCO = 28.26 ppb). Only P1/P2 (regs 28-33) are rewritten in one burst;
 * no PLL reset, so the output keeps running (the change is a pure frequency step). */
int si5351_set_plla_num(uint32_t b)
{
    uint8_t blk[8];
    if (!s_i2c || b >= 1000000u) return -1;
    ms_params(35, b, 1000000, 0, blk);
    return wr_block(28, blk + 2, 6);
}
