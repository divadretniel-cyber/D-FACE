/*
 * dsp.c - per-output HP/LP filters (see dsp.h).
 *
 * Structure: TPT ("topology-preserving transform", trapezoidal integrators, A. Simper) instead
 * of direct-form biquads. Same responses as the pre-warped bilinear biquads, but numerically
 * clean in single precision at low corner frequencies: a DF2T biquad HP at 20 Hz measured a
 * residual of only -71 dB below a -20 dBFS tone (vs -126 dB unfiltered), because its states
 * grow large and their rounding becomes audible. g = tan(pi f / fs).
 *
 *   1st order (6 dB):  G = g / (1 + g);  v = (x - s) G;  lp = v + s;  s = lp + v;  hp = x - lp
 *   2nd order Butterworth SVF (k = 1/Q = sqrt 2):
 *       a1 = 1 / (1 + g (g + k)),  a2 = g a1,  a3 = g a2
 *       v3 = x - ic2;  v1 = a1 ic1 + a2 v3;  v2 = ic2 + a2 ic1 + a3 v3
 *       ic1 = 2 v1 - ic1;  ic2 = 2 v2 - ic2;  lp = v2;  hp = x - k v1 - v2
 *
 * 12 dB = LR2 (two identical 1st-order sections, -6 dB at fc), 24 dB = LR4 (two identical
 * Butterworth sections, -6 dB at fc): an LP and HP at the same corner sum flat (LR2 with one
 * polarity inverted).
 * Runs on core 0 from RAM; samples are scaled as floats in int32 units (no normalisation).
 * A channel whose set has no section active is passed through untouched (bit-exact).
 */
#include <math.h>
#include "pico/stdlib.h"
#include "dsp.h"

enum { SEC_LP1, SEC_HP1, SEC_LP2, SEC_HP2 };
typedef struct { int type; float G, a1, a2, a3; } sec_t;
typedef struct { sec_t s[4]; int n; } chain_t;

#define SVF_K 1.41421356f                           /* 1/Q, Butterworth */

static chain_t s_chain[DSP_SETS];
static uint8_t s_par[DSP_SETS][4];                  /* hp_idx, hp_slope, lp_idx, lp_slope */
static float s_z[16][4][2];                         /* channel 0..7 DAC, 8..15 AES (set 8 + (ch-8)/2) */
static float s_fs = 48000.0f;
static volatile uint32_t s_active_mask;             /* bit per set with n > 0 */

static void make_sec(sec_t *q, float g, int order2, int hp)
{
    q->type = order2 ? (hp ? SEC_HP2 : SEC_LP2) : (hp ? SEC_HP1 : SEC_LP1);
    q->G = g / (1.0f + g);
    q->a1 = 1.0f / (1.0f + g * (g + SVF_K));
    q->a2 = g * q->a1;
    q->a3 = g * q->a2;
}

static int add_filter(sec_t *dst, int idx, int slope, int hp)
{
    if (slope <= 0) return 0;
    if (idx < 0) idx = 0;
    if (idx > DSP_FREQ_MAX) idx = DSP_FREQ_MAX;
    float f = 20.0f * powf(2.0f, (float)idx / 12.0f);
    if (f > 0.45f * s_fs) f = 0.45f * s_fs;
    float g = tanf(3.14159265f * f / s_fs);
    make_sec(&dst[0], g, slope == 3, hp);
    if (slope == 1) return 1;
    dst[1] = dst[0];                                /* LR2 / LR4: two identical sections */
    return 2;
}

static void rebuild(int set)
{
    chain_t c;
    int n = add_filter(c.s, s_par[set][0], s_par[set][1], 1);
    n += add_filter(c.s + n, s_par[set][2], s_par[set][3], 0);
    c.n = n;
    s_chain[set] = c;                               /* same core as the processing: no race */
    if (n) s_active_mask |= 1u << set; else s_active_mask &= ~(1u << set);
}

void dsp_set(int set, int hp_idx, int hp_slope, int lp_idx, int lp_slope)
{
    if (set < 0 || set >= DSP_SETS) return;
    int slopes_changed = (s_par[set][1] != hp_slope) || (s_par[set][3] != lp_slope);
    s_par[set][0] = (uint8_t)hp_idx; s_par[set][1] = (uint8_t)hp_slope;
    s_par[set][2] = (uint8_t)lp_idx; s_par[set][3] = (uint8_t)lp_slope;
    if (slopes_changed)                             /* section layout changed: clear its state */
    {
        int ch0 = set < 8 ? set : 8 + 2 * (set - 8), nch = set < 8 ? 1 : 2;
        for (int c = ch0; c < ch0 + nch; c++)
            for (int i = 0; i < 4; i++) s_z[c][i][0] = s_z[c][i][1] = 0.0f;
    }
    rebuild(set);
}

void dsp_set_rate(int r96)
{
    s_fs = r96 ? 96000.0f : 48000.0f;
    for (int i = 0; i < DSP_SETS; i++) rebuild(i);
}

static inline float __not_in_flash_func(run)(const chain_t *c, float (*z)[2], float x)
{
    for (int i = 0; i < c->n; i++)
    {
        const sec_t *q = &c->s[i];
        float *st = z[i];
        if (q->type <= SEC_HP1)                     /* TPT one-pole */
        {
            float v = (x - st[0]) * q->G, lp = v + st[0];
            st[0] = lp + v;
            x = (q->type == SEC_LP1) ? lp : x - lp;
        }
        else                                        /* TPT state-variable filter */
        {
            float ic1 = st[0], ic2 = st[1];
            float v3 = x - ic2;
            float v1 = q->a1 * ic1 + q->a2 * v3;
            float v2 = ic2 + q->a2 * ic1 + q->a3 * v3;
            st[0] = 2.0f * v1 - ic1;
            st[1] = 2.0f * v2 - ic2;
            x = (q->type == SEC_LP2) ? v2 : x - SVF_K * v1 - v2;
        }
    }
    return x;
}

static inline uint32_t to_word(float y)
{
    if (y > 2147483392.0f) y = 2147483392.0f;
    if (y < -2147483648.0f) y = -2147483648.0f;
    return (uint32_t)(int32_t)y & 0xFFFFFF00u;
}

void __not_in_flash_func(dsp_process_dac)(uint32_t *o8)
{
    uint32_t m = s_active_mask & 0xFFu;
    for (int ch = 0; m; ch++, m >>= 1)
        if (m & 1u) o8[ch] = to_word(run(&s_chain[ch], s_z[ch], (float)(int32_t)o8[ch]));
}

void __not_in_flash_func(dsp_process_aes)(int32_t *lr8)
{
    uint32_t m = (s_active_mask >> 8) & 0xFu;
    for (int k = 0; m; k++, m >>= 1)
        if (m & 1u)
            for (int j = 0; j < 2; j++)
                lr8[2 * k + j] = (int32_t)to_word(run(&s_chain[8 + k], s_z[8 + 2 * k + j], (float)lr8[2 * k + j]));
}
