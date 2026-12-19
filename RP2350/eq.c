/*
 * eq.c - parametric EQ (see eq.h).
 *
 * Same TPT state-variable filter as dsp.c (A. Simper, "linear trapezoidal SVF"), because plain
 * biquads are numerically noisy in single precision at low frequencies - exactly where room EQ
 * works. Per band:
 *     v3 = x - ic2;  v1 = a1 ic1 + a2 v3;  v2 = ic2 + a2 ic1 + a3 v3
 *     ic1 = 2 v1 - ic1;  ic2 = 2 v2 - ic2;  y = m0 x + m1 v1 + m2 v2
 * with g = tan(pi f / fs), A = 10^(dB/40), a1 = 1 / (1 + g (g + k)), a2 = g a1, a3 = g a2:
 *     peak:        k = 1 / (Q A),  m0 = 1,    m1 = k (A^2 - 1),  m2 = 0
 *     low shelf:   g /= sqrt(A), k = 1 / Q,  m0 = 1,    m1 = k (A - 1),     m2 = A^2 - 1
 *     high shelf:  g *= sqrt(A), k = 1 / Q,  m0 = A^2,  m1 = k (1 - A) A,   m2 = 1 - A^2
 * (the same magnitude responses as the RBJ cookbook peaking / shelving biquads with Q).
 * Samples are floats in int32 units (as in dsp.c).
 *
 * Speed (measured on core 0 at 96 kHz, 2026-11-16): the M33 FPU's fused multiply-add takes 3
 * cycles, so the file is built with -ffp-contract=off (VMUL + VADD, 1 cycle each); all channels of
 * a set share the coefficients, so the loops run band by band over the channels. ~36 cycles per
 * band per channel (a Q30 fixed-point DF1 version measured ~31 - not worth the switch).
 *
 * Everything here runs on core 0 (the command handler too): no locking needed.
 */
#include <math.h>
#include <string.h>
#include "pico/stdlib.h"
#include "eq.h"
#include "dac.h"
#include "aes.h"

typedef eq_band_t band_t;
typedef struct { band_t b[EQ_BANDS]; int n; } eqset_t;
typedef struct { int type; float f, g, q; } par_t;

static eqset_t s_set[EQ_SETS];
static par_t s_par[EQ_SETS][EQ_BANDS];
static int s_on[EQ_SETS];
static float s_pre[EQ_SETS] = { 1.0f, 1.0f };          /* linear preamp */
static uint32_t s_mask_req, s_mask;                    /* main outputs: requested / within the limit */
static int s_hp_on;                                    /* headphone set active (within the limit) */
static float s_mk[EQ_SETS];                            /* gain staging, dB, given back after the EQ */
static float s_fs = 48000.0f;
static int s_r96, s_reserve;

/* filter state per channel and band slot: 0..7 = DAC (6, 7 = Phones), 8..15 = AES 1-4 L/R */
static float s_z[16][EQ_BANDS][2];

static void make_band(band_t *b, const par_t *p)
{
    float f = p->f > 0.45f * s_fs ? 0.45f * s_fs : p->f < 10.0f ? 10.0f : p->f;
    float q = p->q < 0.1f ? 0.1f : p->q > 20.0f ? 20.0f : p->q;
    float A = powf(10.0f, p->g / 40.0f), g = tanf(3.14159265f * f / s_fs), k;
    switch (p->type)
    {
        case EQ_LSHELF: g /= sqrtf(A); k = 1.0f / q; b->m0 = 1.0f;  b->m1 = k * (A - 1.0f);     b->m2 = A * A - 1.0f; break;
        case EQ_HSHELF: g *= sqrtf(A); k = 1.0f / q; b->m0 = A * A; b->m1 = k * (1.0f - A) * A; b->m2 = 1.0f - A * A; break;
        default:        k = 1.0f / (q * A);          b->m0 = 1.0f;  b->m1 = k * (A * A - 1.0f); b->m2 = 0.0f;         break;
    }
    b->peak = (p->type != EQ_LSHELF && p->type != EQ_HSHELF);
    b->a1 = 1.0f / (1.0f + g * (g + k));
    b->a2 = g * b->a1;
    b->a3 = g * b->a2;
}

void eq_make_band(eq_band_t *b, int type, float f, float gain_db, float q)
{
    const par_t p = { type, f, gain_db, q };
    make_band(b, &p);
}

static void rebuild(int set)
{
    eqset_t e;
    int n = 0;
    for (int i = 0; i < EQ_BANDS; i++)
        if (s_par[set][i].type != EQ_OFF) { make_band(&e.b[n], &s_par[set][i]); e.b[n].slot = i; n++; }
    e.n = n;
    s_set[set] = e;
}

static void clear_ch(int ch) { memset(s_z[ch], 0, sizeof(s_z[ch])); }

/* channels over the limit stay unprocessed: phones first, then Line 1-6, then AES 1-4 */
static void apply_limit(void)
{
    int left = (s_r96 ? EQ_MAX_CH_96K : EQ_MAX_CH_48K) - s_reserve
               - (s_r96 && s_reserve >= 2);        /* two inputs with drive cost > 2 channels at 96k */
    int hp = s_on[1] && left >= 2;
    if (hp) left -= 2;
    uint32_t m = 0;
    if (s_on[0])
    {
        for (int k = 0; k < 6; k++)
            if (((s_mask_req >> k) & 1u) && left >= 1) { m |= 1u << k; left--; }
        for (int k = 0; k < 4; k++)
            if (((s_mask_req >> (8 + k)) & 1u) && left >= 2) { m |= 1u << (8 + k); left -= 2; }
    }
    /* channels that start being processed begin from a clean state */
    uint32_t on = m & ~s_mask;
    for (int k = 0; k < 6; k++) if ((on >> k) & 1u) clear_ch(k);
    for (int k = 0; k < 4; k++) if ((on >> (8 + k)) & 1u) { clear_ch(8 + 2 * k); clear_ch(9 + 2 * k); }
    if (hp && !s_hp_on) { clear_ch(6); clear_ch(7); }
    s_mask = m;
    s_hp_on = hp;
    /* gain staging: processed channels get the set's make-up back at the volume stage */
    uint8_t st0 = (uint8_t)(s_mk[0] * 2.0f + 0.5f), st1 = (uint8_t)(s_mk[1] * 2.0f + 0.5f);
    for (int k = 0; k < 6; k++) dac_set_makeup(k, ((m >> k) & 1u) ? st0 : 0);
    dac_set_makeup(6, hp ? st1 : 0); dac_set_makeup(7, hp ? st1 : 0);
    float g0 = powf(10.0f, s_mk[0] / 20.0f);
    for (int k = 0; k < 4; k++) aes_set_makeup(k, ((m >> (8 + k)) & 1u) ? g0 : 1.0f);
}

void eq_set_band(int set, int band, int type, float f, float gain_db, float q)
{
    if (set < 0 || set >= EQ_SETS || band < 0 || band >= EQ_BANDS) return;
    if (type < EQ_OFF || type > EQ_HSHELF) type = EQ_OFF;
    par_t *p = &s_par[set][band];
    if (p->type == EQ_OFF && type != EQ_OFF)             /* band switched on: clean state */
        for (int c = 0; c < 16; c++) s_z[c][band][0] = s_z[c][band][1] = 0.0f;
    p->type = type; p->f = f; p->g = gain_db; p->q = q;
    rebuild(set);
}

void eq_set_cfg(int set, int on, uint32_t mask, float pre_db, float mk_db)
{
    if (set >= 0 && set < EQ_SETS) s_mk[set] = mk_db < 0.0f ? 0.0f : mk_db > 24.0f ? 24.0f : mk_db;
    if (set < 0 || set >= EQ_SETS) return;
    if (pre_db > 0.0f) pre_db = 0.0f;
    if (pre_db < -60.0f) pre_db = -60.0f;                 /* manual preamp + gain staging */
    s_pre[set] = powf(10.0f, pre_db / 20.0f);
    s_on[set] = on != 0;
    if (set == 0) s_mask_req = mask & 0xF3Fu;
    apply_limit();
}

void eq_set_reserve(int n) { s_reserve = n; apply_limit(); }

void eq_set_rate(int r96)
{
    s_r96 = r96 != 0;
    s_fs = r96 ? 96000.0f : 48000.0f;
    for (int s = 0; s < EQ_SETS; s++) rebuild(s);
    apply_limit();
}

/* nch channels at once (shared coefficients), band by band: x[c] in/out, z[c] = channel state */
static void __not_in_flash_func(run_n)(int set, float (*const *z)[2], float *x, int nch)
{
    const eqset_t *e = &s_set[set];
    for (int i = 0; i < e->n; i++)
    {
        const band_t *b = &e->b[i];
        const int sl = b->slot;
        const float a1 = b->a1, a2 = b->a2, a3 = b->a3, m0 = b->m0, m1 = b->m1, m2 = b->m2;
        if (b->peak)                                     /* y = x + m1 v1 (most bands) */
        {
            for (int c = 0; c < nch; c++)
            {
                float *st = z[c][sl];
                float ic1 = st[0], ic2 = st[1], xi = x[c];
                float v3 = xi - ic2;
                float v1 = a1 * ic1 + a2 * v3;
                float v2 = ic2 + a2 * ic1 + a3 * v3;
                st[0] = v1 + v1 - ic1;
                st[1] = v2 + v2 - ic2;
                x[c] = xi + m1 * v1;
            }
            continue;
        }
        for (int c = 0; c < nch; c++)
        {
            float *st = z[c][sl];
            float ic1 = st[0], ic2 = st[1], xi = x[c];
            float v3 = xi - ic2;
            float v1 = a1 * ic1 + a2 * v3;
            float v2 = ic2 + a2 * ic1 + a3 * v3;
            st[0] = v1 + v1 - ic1;
            st[1] = v2 + v2 - ic2;
            x[c] = m0 * xi + m1 * v1 + m2 * v2;
        }
    }
}

static inline int32_t __not_in_flash_func(to_s32)(float y)
{
    if (y > 2147483392.0f) y = 2147483392.0f;
    if (y < -2147483648.0f) y = -2147483648.0f;
    return (int32_t)y;
}

void __not_in_flash_func(eq_process_dac)(uint32_t *o8)
{
    float x[8];
    float (*zp[8])[2];
    int idx[8], n = 0;
    uint32_t m = s_mask & 0x3Fu;
    if (m && s_set[0].n)
    {
        const float pre = s_pre[0];
        for (int k = 0; k < 6; k++)
            if ((m >> k) & 1u) { idx[n] = k; zp[n] = s_z[k]; x[n] = (float)(int32_t)o8[k] * pre; n++; }
        run_n(0, zp, x, n);
        for (int c = 0; c < n; c++) o8[idx[c]] = (uint32_t)to_s32(x[c]) & 0xFFFFFF00u;
    }
    if (s_hp_on && s_set[1].n)
    {
        const float pre = s_pre[1];
        x[0] = (float)(int32_t)o8[6] * pre; x[1] = (float)(int32_t)o8[7] * pre;
        zp[0] = s_z[6]; zp[1] = s_z[7];
        run_n(1, zp, x, 2);
        o8[6] = (uint32_t)to_s32(x[0]) & 0xFFFFFF00u;
        o8[7] = (uint32_t)to_s32(x[1]) & 0xFFFFFF00u;
    }
}

void __not_in_flash_func(eq_process_aes)(int32_t *lr8)
{
    uint32_t m = (s_mask >> 8) & 0xFu;
    if (!m || !s_set[0].n) return;
    float x[8];
    float (*zp[8])[2];
    int idx[8], n = 0;
    const float pre = s_pre[0];
    for (int k = 0; k < 4; k++)
        if ((m >> k) & 1u)
            for (int j = 0; j < 2; j++)
            { idx[n] = 2 * k + j; zp[n] = s_z[8 + 2 * k + j]; x[n] = (float)lr8[2 * k + j] * pre; n++; }
    run_n(0, zp, x, n);
    for (int c = 0; c < n; c++) lr8[idx[c]] = (int32_t)((uint32_t)to_s32(x[c]) & 0xFFFFFF00u);
}
