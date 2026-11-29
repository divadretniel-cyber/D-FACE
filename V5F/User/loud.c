/*
 * loud.c - K-weighted loudness blocks and L/R correlation (see loud.h).
 *
 * K-weighting (ITU-R BS.1770-4): stage 1 high shelf (+4 dB, f0 1681.97 Hz, Q 0.7072), stage 2
 * high-pass "RLB" (f0 38.135 Hz, Q 0.5003), coefficients from the analog prototypes (as
 * pyloudnorm), so 96 kHz is exact too. Fixed-point Direct Form I: Q29 coefficients (stage-1 b1
 * is about -2.7), 64-bit accumulators, 24-bit samples. ~4 biquads per frame: a few % of the V5F.
 * Calibration: a 0 dBFS 997 Hz sine in one channel gives a mean square of ~0.5 x K gain ->
 * -0.691 + 10 log10(...) = -3.0 LUFS on the page, as specified.
 */
#include <math.h>
#include "loud.h"
#include "../../V3F/User/ipc_shared.h"

typedef struct { int32_t b0, b1, b2, a1, a2; } bq_t;       /* Q29, a already negated */
typedef struct { int32_t x1, x2, y1, y2; } st_t;

static bq_t s_k1, s_k2;
static st_t s_st[2][2];                  /* [channel][stage] */
static uint32_t s_block, s_n;            /* samples per block, samples so far */
static int64_t s_e[2], s_lr, s_ll, s_rr; /* K-weighted energy L/R; correlation sums */

static int32_t q29(double v) { return (int32_t)lrint(v * 536870912.0); }

void Loud_SetRate(uint32_t rate)
{
    const double pi = 3.14159265358979323846, fs = (double)rate;
    /* stage 1: high shelf */
    double f0 = 1681.974450955533, G = 3.999843853973347, Q = 0.7071752369554196;
    double K = tan(pi * f0 / fs), Vh = pow(10.0, G / 20.0), Vb = pow(Vh, 0.4996667741545416);
    double a0 = 1.0 + K / Q + K * K;
    s_k1.b0 = q29((Vh + Vb * K / Q + K * K) / a0);
    s_k1.b1 = q29(2.0 * (K * K - Vh) / a0);
    s_k1.b2 = q29((Vh - Vb * K / Q + K * K) / a0);
    s_k1.a1 = q29(-2.0 * (K * K - 1.0) / a0);
    s_k1.a2 = q29(-(1.0 - K / Q + K * K) / a0);
    /* stage 2: high-pass (b = 1, -2, 1) */
    f0 = 38.13547087602444; Q = 0.5003270373238773;
    K = tan(pi * f0 / fs);
    a0 = 1.0 + K / Q + K * K;
    s_k2.b0 = q29(1.0); s_k2.b1 = q29(-2.0); s_k2.b2 = q29(1.0);
    s_k2.a1 = q29(-2.0 * (K * K - 1.0) / a0);
    s_k2.a2 = q29(-(1.0 - K / Q + K * K) / a0);
    for (int c = 0; c < 2; c++) for (int k = 0; k < 2; k++) s_st[c][k] = (st_t){ 0, 0, 0, 0 };
    s_block = rate / 10u;                /* 100 ms */
    s_n = 0; s_e[0] = s_e[1] = s_lr = s_ll = s_rr = 0;
}

static inline int32_t biquad(const bq_t *q, st_t *s, int32_t x)
{
    int64_t acc = (int64_t)q->b0 * x + (int64_t)q->b1 * s->x1 + (int64_t)q->b2 * s->x2 +
                  (int64_t)q->a1 * s->y1 + (int64_t)q->a2 * s->y2;
    int32_t y = (int32_t)((acc + (1 << 28)) >> 29);
    s->x2 = s->x1; s->x1 = x;
    s->y2 = s->y1; s->y1 = y;
    return y;
}

static int16_t db100(int64_t e, uint32_t n)      /* mean square re full scale (2^46), 0.01 dB */
{
    if (e <= 0 || !n) return -12000;
    float ms = (float)e / (float)n / 70368744177664.0f;   /* 2^46 */
    float d = 10.0f * log10f(ms);
    if (d < -120.0f) d = -120.0f;
    if (d > 30.0f) d = 30.0f;
    return (int16_t)lrintf(d * 100.0f);
}

void Loud_Push(int32_t l, int32_t r)
{
    if (!s_block) return;
    int32_t kl = biquad(&s_k2, &s_st[0][1], biquad(&s_k1, &s_st[0][0], l));
    int32_t kr = biquad(&s_k2, &s_st[1][1], biquad(&s_k1, &s_st[1][0], r));
    s_e[0] += (int64_t)kl * kl;
    s_e[1] += (int64_t)kr * kr;
    s_lr += (int64_t)l * r;
    s_ll += (int64_t)l * l;
    s_rr += (int64_t)r * r;
    if (++s_n < s_block) return;

    uint32_t seq = SHM.loud_seq;
    volatile int16_t *b = SHM.loud_blk[seq % 16u];
    b[0] = db100(s_e[0], s_n);
    b[1] = db100(s_e[1], s_n);
    /* correlation: 0 when a side is below ~-100 dBFS rms (meaningless) */
    const int64_t floor = (int64_t)s_n * 4096;               /* rms 2^6 of full scale 2^23 */
    if (s_ll > floor && s_rr > floor)
    {
        float c = (float)s_lr / sqrtf((float)s_ll * (float)s_rr);
        b[2] = (int16_t)lrintf((c > 1.0f ? 1.0f : c < -1.0f ? -1.0f : c) * 1000.0f);
    }
    else b[2] = 0;
    b[3] = 0;
    SHM.loud_seq = seq + 1u;
    s_n = 0; s_e[0] = s_e[1] = s_lr = s_ll = s_rr = 0;
}
