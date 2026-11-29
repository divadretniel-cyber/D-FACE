/*
 * rta.c - fixed-point real-time analyser (see rta.h). Band layout, normalisation and
 * ballistics follow USB_Test/src/rta.c.
 *
 * 8192-point real FFT (2026-11-16, was 2048): computed as a 4096-point complex FFT of
 * z[m] = x[2m] + j x[2m+1] plus a split pass,
 *     X[k] = Fe[k] + W_N^k Fo[k],  Fe = (Z[k] + Z*[M-k]) / 2,  Fo = (Z[k] - Z*[M-k]) / 2j,
 * integer radix-2 DIT, Q31 twiddles from one quarter-wave sine table. Bin width 5.9 Hz at
 * 48 kHz, 11.7 Hz at 96 kHz; 28 or 56 bands (SHM.rta_nb). A new spectrum every 42.7 ms (hop 2048 / 4096 samples, overlapping
 * windows), so the ballistics are unchanged.
 *
 * Scaling: input s24 << 7 (half of Q31 full scale) times the Hann window; every complex stage
 * halves (a + b*w)/2 and the split quarters (Fe/2, Fo/2), so nothing can overflow and the result
 * is X / 8192. A full-scale sine then gives |X_bin| ~ 2^30 * 0.5 (Hann) / 2 = 2^28 -> 0 dB, as before.
 *
 * Memory: the work arrays + sine table (40 KB, hot) in the V5F DTCM; the input ring, half the
 * window and the bit-reversal table (60 KB) in RTA_SHARED_ADDR (shared SRAM, cut out of the V3F
 * RAM region). A block is the newest N samples of a ring of N + 1024: the writer has 1024 free
 * slots (>= 10 ms) before it reaches the block, far more than the 4 load steps take.
 *
 * Every Rta_Poll() call does one bounded step (load quarter, half a butterfly stage, half the
 * split/band sums, ballistics), so the main loop is never held up for long.
 */
#include <math.h>
#include <string.h>
#include "rta.h"
#include "../../V3F/User/ipc_shared.h"

#define FFT_N     8192                 /* real points */
#define FFT_M     4096                 /* complex points */
#define FFT_MBITS 12
#define RING      (FFT_N + 1024)
#define DB_MIN    (-60.0f)
#define ATTACK    0.6f
#define DECAY     0.15f
#define PEAK_HOLD_BLOCKS 19            /* 800 ms / 42.7 ms */
#define PEAK_DECAY       0.02f

typedef struct
{
    int32_t  ring[RING];               /* mono input, 24-bit */
    int32_t  win[FFT_N / 2];           /* Hann, Q31, first half (symmetric) */
    uint16_t rev[FFT_M];               /* bit reversal, 12 bits */
} rta_shared_t;
_Static_assert(sizeof(rta_shared_t) <= RTA_SHARED_SIZE, "RTA buffers exceed RTA_SHARED_SIZE");
#define SH (*(rta_shared_t *)RTA_SHARED_ADDR)

static int32_t s_re[FFT_M], s_im[FFT_M];        /* DTCM: work */
static int32_t s_sin[FFT_N / 4 + 1];            /* DTCM: sin(2 pi k / N), Q31, k = 0..N/4 */
static uint32_t s_wpos, s_since, s_hop = 2048;   /* ring write position, samples since last block */
static int32_t s_start = -1;                     /* ring index of the block being loaded */
static uint16_t s_blo[RTA_MAXB], s_bhi[RTA_MAXB];
static int s_nb = 28;                            /* bands in use (SHM.rta_nb: 28 or 56) */
static uint32_t s_rate = 48000u;
static int s_bsplit;                             /* bands [0, split) in step A, the rest in step B */
static int64_t s_bp[RTA_MAXB];
static float s_lvl[RTA_MAXB], s_pk[RTA_MAXB];
static uint8_t s_pk_hold[RTA_MAXB];
static int s_step = -1;

enum { ST_LOAD = 0, ST_FFT = 4, ST_BANDA = ST_FFT + 2 * FFT_MBITS, ST_BANDB, ST_OUT };

static inline int32_t q31(float x)
{
    if (x >= 1.0f) return 0x7FFFFFFF;
    if (x <= -1.0f) return (int32_t)0x80000000;
    return (int32_t)(x * 2147483648.0f);
}

static inline int32_t mul31(int32_t a, int32_t b) { return (int32_t)(((int64_t)a * b) >> 31); }

/* cos / sin of 2 pi k / N for k in [0, N/2) from the quarter-wave table */
static inline void twid(int k, int32_t *c, int32_t *s)
{
    if (k <= FFT_N / 4) { *c = s_sin[FFT_N / 4 - k]; *s = s_sin[k]; }
    else { *c = -s_sin[k - FFT_N / 4]; *s = s_sin[FFT_N / 2 - k]; }
}

void Rta_Init(void)
{
    const float pi = 3.14159265358979f;
    for (int i = 0; i < FFT_N / 2; i++) SH.win[i] = q31(0.5f - 0.5f * cosf(2.0f * pi * (float)i / (FFT_N - 1)));
    for (int i = 0; i < FFT_M; i++)
    {
        uint32_t r = 0;
        for (int b = 0; b < FFT_MBITS; b++) if (i & (1 << b)) r |= 1u << (FFT_MBITS - 1 - b);
        SH.rev[i] = (uint16_t)r;
    }
    for (int k = 0; k <= FFT_N / 4; k++) s_sin[k] = q31(sinf(2.0f * pi * (float)k / FFT_N));
    memset(SH.ring, 0, sizeof(SH.ring));
    Rta_SetRate(48000u);
}

/* band edges (bin width = rate / N) for s_nb bands and the A/B step split. The edges are made
 * monotone (a band starts where the previous one ended, at least one bin each), so narrow low
 * bands never show the same bin twice (1/6 octave is under one bin below ~50 Hz at 48 kHz). */
static void set_bands(void)
{
    float bin_hz = (float)s_rate / FFT_N, lmin = log10f(31.5f), lmax = log10f(16000.0f);
    int total = 0, prev_hi = 1;
    for (int b = 0; b < s_nb; b++)
    {
        float flo = powf(10.0f, lmin + (lmax - lmin) * (float)b / (float)s_nb);
        float fhi = powf(10.0f, lmin + (lmax - lmin) * (float)(b + 1) / (float)s_nb);
        int lo = (int)(flo / bin_hz + 0.5f), hi = (int)(fhi / bin_hz + 0.5f);
        if (lo < prev_hi) lo = prev_hi;
        if (hi <= lo) hi = lo + 1;
        if (hi > FFT_N / 2) hi = FFT_N / 2;
        if (lo >= hi) lo = hi - 1;
        s_blo[b] = (uint16_t)lo;
        s_bhi[b] = (uint16_t)hi;
        prev_hi = hi;
        total += hi - lo;
    }
    int acc = 0;
    s_bsplit = s_nb;
    for (int b = 0; b < s_nb; b++) { acc += s_bhi[b] - s_blo[b]; if (acc >= total / 2) { s_bsplit = b + 1; break; } }
    for (int b = 0; b < RTA_MAXB; b++) { s_lvl[b] = s_pk[b] = 0.0f; s_pk_hold[b] = 0; }
}

/* sample rate: band edges + hop (one spectrum per 42.7 ms) */
void Rta_SetRate(uint32_t rate)
{
    s_rate = rate;
    set_bands();
    s_hop = rate > 48000u ? 4096u : 2048u;
    s_since = 0;
    s_step = -1;
    s_start = -1;
}

void Rta_Push(int32_t mono24)
{
    SH.ring[s_wpos] = mono24;
    if (++s_wpos >= RING) s_wpos = 0;
    if (++s_since < s_hop) return;
    s_since = 0;
    if (s_step < 0 && s_start < 0)                /* idle: next block = the newest N samples */
    {
        int32_t st = (int32_t)s_wpos - FFT_N;
        if (st < 0) st += RING;
        s_start = st;
    }                                             /* else: still busy, skip this hop */
}

/* load a quarter: windowed, packed as z[m] = x[2m] + j x[2m+1], bit-reversed */
static void load(int q)
{
    const int m0 = q * (FFT_M / 4), m1 = m0 + FFT_M / 4;
    for (int m = m0; m < m1; m++)
    {
        int i0 = 2 * m, i1 = 2 * m + 1;
        int32_t w0 = SH.win[i0 < FFT_N / 2 ? i0 : FFT_N - 1 - i0];
        int32_t w1 = SH.win[i1 < FFT_N / 2 ? i1 : FFT_N - 1 - i1];
        int r0 = s_start + i0, r1 = s_start + i1;
        if (r0 >= RING) r0 -= RING;
        if (r1 >= RING) r1 -= RING;
        int j = SH.rev[m];
        s_re[j] = mul31(SH.ring[r0] << 7, w0);
        s_im[j] = mul31(SH.ring[r1] << 7, w1);
    }
}

/* half of butterfly stage st (part 0/1 = first / second half of the M/2 butterflies) */
static void stage(int st, int part)
{
    const int half = 1 << st, tw_step = (FFT_M >> (st + 1)) * 2;   /* W_M^(k M/len) = W_N^(2 k M/len) */
    const int t0 = part * (FFT_M / 4), t1 = t0 + FFT_M / 4;
    for (int t = t0; t < t1; t++)
    {
        int g = t >> st, k = t & (half - 1);
        int a = (g << (st + 1)) + k, b = a + half;
        int32_t c, s;
        twid(k * tw_step, &c, &s);                                  /* W = c - j s */
        int32_t br = mul31(s_re[b], c) + mul31(s_im[b], s);
        int32_t bi = mul31(s_im[b], c) - mul31(s_re[b], s);
        int32_t ar = s_re[a] >> 1, ai = s_im[a] >> 1;
        br >>= 1; bi >>= 1;
        s_re[a] = ar + br; s_im[a] = ai + bi;
        s_re[b] = ar - br; s_im[b] = ai - bi;
    }
}

/* split pass for the bins of bands [b0, b1): |X[k]|^2 summed per band */
static void band_sums(int b0, int b1)
{
    for (int b = b0; b < b1; b++)
    {
        int64_t p = 0;
        for (int k = s_blo[b]; k < s_bhi[b]; k++)
        {
            int km = (FFT_M - k) & (FFT_M - 1);
            int32_t a = s_re[k], bb = s_im[k], c = s_re[km], d = s_im[km];
            /* Fe, Fo with one extra halving: Z is X/4096 (12 halved stages), so this gives X/8192
             * (= X/N as before) and |X/N| <= 2^30 can never overflow */
            int32_t fer = (a >> 2) + (c >> 2), fei = (bb >> 2) - (d >> 2);   /* Fe / 2 */
            int32_t f_r = (bb >> 2) + (d >> 2), f_i = (c >> 2) - (a >> 2);   /* Fo / 2 */
            int32_t co, si;
            twid(k, &co, &si);                                            /* W = co - j si */
            int32_t xr = fer + mul31(f_r, co) + mul31(f_i, si);
            int32_t xi = fei + mul31(f_i, co) - mul31(f_r, si);
            int32_t r = xr >> 8, i = xi >> 8;
            p += (int64_t)r * r + (int64_t)i * i;
        }
        s_bp[b] = p;
    }
}

/* auto-gain (SHM.rta_agc_ms / rta_head from the V3F, like the output VU): the loudest band is
 * followed with a one-pole (rise = agc time, fall = 3x slower) and the 60 dB window is shifted so
 * its top sits rta_head dB above it. Only gain, never below 0 dB; frozen while silent. */
#define AGC_BLOCK_MS 42.67f                              /* one spectrum per 42.7 ms (both rates) */
static float s_agc_ref = -6.0f, s_agc_ms_k;              /* reference (dB) / time it was computed for */
static float s_agc_up, s_agc_dn;

static float agc_top(const float *db)
{
    uint32_t ms = SHM.rta_agc_ms;
    if (ms == 0u || ms > 10000u) return 0.0f;
    if ((float)ms != s_agc_ms_k)                         /* coefficients only on a change (soft-float exp) */
    {
        s_agc_ms_k = (float)ms;
        s_agc_up = 1.0f - expf(-AGC_BLOCK_MS / (float)ms);
        s_agc_dn = 1.0f - expf(-AGC_BLOCK_MS / (3.0f * (float)ms));
    }
    float m = -150.0f;
    for (int b = 0; b < s_nb; b++) if (db[b] > m) m = db[b];
    if (m > -80.0f)
    {
        s_agc_ref += (m - s_agc_ref) * (m > s_agc_ref ? s_agc_up : s_agc_dn);
        if (s_agc_ref < -54.0f) s_agc_ref = -54.0f;
        if (s_agc_ref > 0.0f) s_agc_ref = 0.0f;
    }
    float top = s_agc_ref + (float)(SHM.rta_head > 24u ? 24u : SHM.rta_head);
    return top > 0.0f ? 0.0f : top;
}

static void bands_out(void)
{
    /* |X|^2 in units of 2^16 per component^2 (>> 8 each): full-scale sine -> 2^40 */
    const float REF_DB = 120.4119983f;                     /* 10 log10(2^40) */
    float dbs[RTA_MAXB];
    for (int b = 0; b < s_nb; b++)
    {
        int64_t p = s_bp[b];
        dbs[b] = p > 0 ? 10.0f * log10f((float)p) - REF_DB : -150.0f;
    }
    const float top = agc_top(dbs);
    for (int b = 0; b < s_nb; b++)
    {
        float db = dbs[b] - top;
        float frac = (db - DB_MIN) / -DB_MIN;
        if (frac < 0.0f) frac = 0.0f;
        if (frac > 1.0f) frac = 1.0f;
        s_lvl[b] += (frac > s_lvl[b] ? ATTACK : DECAY) * (frac - s_lvl[b]);
        if (s_lvl[b] > s_pk[b]) { s_pk[b] = s_lvl[b]; s_pk_hold[b] = PEAK_HOLD_BLOCKS; }
        else if (s_pk_hold[b]) s_pk_hold[b]--;
        else { s_pk[b] -= PEAK_DECAY; if (s_pk[b] < s_lvl[b]) s_pk[b] = s_lvl[b]; }
        SHM.rta_lv[b] = (uint8_t)(s_lvl[b] * 255.0f + 0.5f);
        SHM.rta_pk[b] = (uint8_t)(s_pk[b] * 255.0f + 0.5f);
    }
    SHM.rta_nb_done = (uint32_t)s_nb;
    SHM.rta_seq++;
}

void Rta_Poll(void)
{
    if (s_step < 0)
    {
        if (s_start < 0) return;
        int nb = SHM.rta_nb == 56u ? 56 : 28;          /* band count chosen on the V3F */
        if (nb != s_nb) { s_nb = nb; set_bands(); }
        s_step = ST_LOAD;
    }
    if (s_step < ST_FFT)
    {
        load(s_step - ST_LOAD);
        if (s_step == ST_FFT - 1) s_start = -1;          /* block copied: the next can be taken */
    }
    else if (s_step < ST_BANDA) { int i = s_step - ST_FFT; stage(i >> 1, i & 1); }
    else if (s_step == ST_BANDA) band_sums(0, s_bsplit);
    else if (s_step == ST_BANDB) band_sums(s_bsplit, s_nb);
    else { bands_out(); s_step = -1; return; }
    s_step++;
}
