/*
 * fx.c - input effects for the direct monitor (see fx.h).
 *
 * Low cut and EQ bands are the TPT state-variable filters of eq.c. Compressor: feed-forward, peak
 * level in dB, 6 dB soft knee, then the gain reduction is smoothed in dB ("decoupled": instant rise +
 * release, followed by the attack one-pole, Giannoulis et al. 2012). log2 / 2^x are polynomials that
 * are exact at the octave borders (no gain steps); error < 0.002 dB.
 * Types: each has its knee and, for Opto / FET, a slow memory of the gain reduction: the release runs
 * quickly down to a share (beta) of that memory and then follows it - short peaks let go fast, long
 * compression slowly. All feed-forward: a feedback loop would be unstable with 20 us attack at 20:1.
 * Drive: rational tanh, unity gain for small signals; tube = biased (even harmonics) + DC blocker.
 * No oversampling, so keep it subtle.
 * Switching an input on / off cross-fades dry <-> processed over 10 ms (no click).
 * Everything here runs on core 0 (the command handler too): no locking needed.
 */
#include <math.h>
#include <string.h>
#include "pico/stdlib.h"
#include "fx.h"
#include "eq.h"

#define NSEC (FX_BANDS + 2)                            /* 0 = low cut, 1.. = EQ bands, last = 1st-order low cut */
#define TUBE_BIAS 0.35f

typedef struct { int type; float f, g, q; } par_t;
typedef struct
{
    /* settings */
    int flags, type, tube, drive, lc18;
    float hz, thr, ratio, att, rel, mk;
    par_t p[FX_BANDS];
    /* derived */
    eq_band_t s[NSEC];
    int n;
    float slope, ca, cr, mk_t;                          /* 1 - 1/ratio, smoothing, make-up in log2 units */
    float knee, kq, beta, csa, csr;                     /* knee dB, 0.5 / knee, release memory */
    float dg, dout, db, d0, kdc;                        /* drive: input gain, output gain, bias, f(bias), DC blocker */
    /* state */
    float z[NSEC][2];
    float g1, gr, slow, mk_cur, wet, dc;                /* dB, dB, dB, log2, 0..1, DC */
} in_t;

static in_t s_in[FX_INS];
static float s_fs = 48000.0f, s_fade = 1.0f / 480.0f, s_kmk = 0.002f;
volatile uint32_t g_fx_run, g_fx_capture;

static inline float shape(float u)                     /* ~tanh(u), |u| <= 3 exact +-1 at the ends */
{
    if (u > 3.0f) u = 3.0f;
    if (u < -3.0f) u = -3.0f;
    const float q = u * u;
    return u * (27.0f + q) / (27.0f + 9.0f * q);
}

static float onepole(float ms) { return 1.0f - expf(-1000.0f / (ms * s_fs)); }

static void rebuild(in_t *c)
{
    int n = 0;
    if (c->flags & FX_F_LOWCUT)                         /* 2nd-order Butterworth high-pass: x - k v1 - v2 */
    {
        const float k = c->lc18 ? 1.0f : 1.41421356f, g = tanf(3.14159265f * c->hz / s_fs);
        eq_band_t *b = &c->s[n++];
        b->a1 = 1.0f / (1.0f + g * (g + k));
        b->a2 = g * b->a1;
        b->a3 = g * b->a2;
        b->m0 = 1.0f; b->m1 = -k; b->m2 = -1.0f;
        b->slot = 0; b->peak = 0;
        if (c->lc18)                                    /* 3rd-order Butterworth: + s / (s + 1) = */
        {                                               /* (s^2 + s) / (s + 1)^2 in the same filter */
            b = &c->s[n++];
            b->a1 = 1.0f / (1.0f + g * (g + 2.0f));
            b->a2 = g * b->a1;
            b->a3 = g * b->a2;
            b->m0 = 1.0f; b->m1 = -1.0f; b->m2 = -1.0f;
            b->slot = NSEC - 1; b->peak = 0;
        }
    }
    for (int i = 0; i < FX_BANDS; i++)
        if (c->p[i].type != EQ_OFF)
        {
            eq_make_band(&c->s[n], c->p[i].type, c->p[i].f, c->p[i].g, c->p[i].q);
            c->s[n++].slot = i + 1;
        }
    c->n = n;
    const int comp = (c->flags & FX_F_COMP) != 0;
    c->slope = comp && c->ratio > 1.0f ? 1.0f - 1.0f / c->ratio : 0.0f;
    c->mk_t = comp ? c->mk * 0.16609640f : 0.0f;        /* dB -> log2 */
    c->ca = onepole(c->att < 0.02f ? 0.02f : c->att);
    c->cr = onepole(c->rel < 1.0f ? 1.0f : c->rel);
    c->knee = c->type == FX_OPTO ? 16.0f : c->type == FX_FET ? 3.0f : 6.0f;
    c->kq = 0.5f / c->knee;
    c->beta = c->type == FX_OPTO ? 0.5f : c->type == FX_FET ? 0.25f : 0.0f;
    c->csa = onepole(c->type == FX_OPTO ? 700.0f : 300.0f);
    c->csr = onepole(c->type == FX_OPTO ? 1500.0f : 400.0f);
    const float g = powf(10.0f, (-14.0f + 0.28f * (float)c->drive) / 20.0f);    /* -14 .. +14 dB into the shaper */
    c->db = c->tube ? TUBE_BIAS : 0.0f;
    c->d0 = shape(c->db);
    const float e = 1e-3f, sl = (shape(c->db + e) - shape(c->db - e)) / (2.0f * e);
    c->dg = g / 2147483648.0f;
    c->dout = 2147483648.0f / (g * sl);
    c->kdc = c->tube ? onepole(32.0f) : 0.0f;           /* 5 Hz */
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* the output EQ gives up channels at once, but gets them back only when the fade-out is over: both
 * together overload core 0 at 96 kHz */
void fx_poll(void)
{
    static uint32_t last;
    const uint32_t m = g_fx_run;
    if (m == last) return;
    last = m;
    eq_set_reserve((int)((m & 1u) + (m >> 1)));
}

void fx_set_cfg(int in, int flags, float hz, float thr, float ratio, float att, float rel, float mk)
{
    if (in < 0 || in >= FX_INS) return;
    in_t *c = &s_in[in];
    hz = clampf(hz, 10.0f, 1000.0f); thr = clampf(thr, -80.0f, 20.0f); ratio = clampf(ratio, 1.0f, 100.0f);
    att = clampf(att, 0.02f, 500.0f); rel = clampf(rel, 1.0f, 5000.0f); mk = clampf(mk, -40.0f, 60.0f);
    if (flags == c->flags && hz == c->hz && thr == c->thr && ratio == c->ratio && att == c->att &&
        rel == c->rel && mk == c->mk) return;           /* the MCU repeats everything (RP restart) */
    const uint32_t bit = 1u << in;
    if ((flags & FX_F_LOWCUT) && !(c->flags & FX_F_LOWCUT)) c->z[0][0] = c->z[0][1] = c->z[NSEC - 1][0] = c->z[NSEC - 1][1] = 0.0f;
    c->flags = flags; c->hz = hz; c->thr = thr; c->ratio = ratio; c->att = att; c->rel = rel; c->mk = mk;
    rebuild(c);
    if ((flags & FX_F_ON) && !(g_fx_run & bit))         /* start from a clean state */
    {
        memset(c->z, 0, sizeof(c->z));
        c->g1 = c->gr = c->slow = c->dc = c->wet = 0.0f;
        c->mk_cur = c->mk_t;
        g_fx_run |= bit;                                /* cleared by fx_process after the fade-out */
    }
    fx_poll();
    g_fx_capture = ((s_in[0].flags | s_in[1].flags) & FX_F_CAPTURE) != 0;
}

void fx_set_model(int in, int type, int tube, int drive, int lc18)
{
    if (in < 0 || in >= FX_INS) return;
    in_t *c = &s_in[in];
    if (type < FX_CLEAN || type > FX_FET) type = FX_CLEAN;
    if (drive < 0) drive = 0;
    if (drive > 100) drive = 100;
    tube = tube != 0; lc18 = lc18 != 0;
    if (type == c->type && tube == c->tube && drive == c->drive && lc18 == c->lc18) return;
    if (type != c->type) c->slow = 0.0f;
    if (lc18 && !c->lc18) c->z[NSEC - 1][0] = c->z[NSEC - 1][1] = 0.0f;
    if (tube != c->tube || !c->drive) c->dc = 0.0f;
    c->type = type; c->tube = tube; c->drive = drive; c->lc18 = lc18;
    rebuild(c);
}

void fx_set_band(int in, int band, int type, float f, float gain_db, float q)
{
    if (in < 0 || in >= FX_INS || band < 0 || band >= FX_BANDS) return;
    if (type < EQ_OFF || type > EQ_HSHELF) type = EQ_OFF;
    in_t *c = &s_in[in];
    par_t *p = &c->p[band];
    if (p->type == type && p->f == f && p->g == gain_db && p->q == q) return;
    if (p->type == EQ_OFF) c->z[band + 1][0] = c->z[band + 1][1] = 0.0f;
    p->type = type; p->f = f; p->g = gain_db; p->q = q;
    rebuild(c);
}

void fx_set_rate(int r96)                               /* after eq_set_rate(): eq_make_band uses its rate */
{
    s_fs = r96 ? 96000.0f : 48000.0f;
    s_fade = 100.0f / s_fs;                             /* 10 ms */
    s_kmk = 96.0f / s_fs;                               /* make-up changes: ~10 ms one-pole */
    for (int i = 0; i < FX_INS; i++) rebuild(&s_in[i]);
}

static inline float __not_in_flash_func(log2_fast)(float x)      /* x > 0, normal */
{
    union { float f; uint32_t u; } v = { .f = x };
    const int e = (int)(v.u >> 23) - 127;
    v.u = (v.u & 0x007FFFFFu) | 0x3F800000u;
    const float t = v.f - 1.0f;
    return (float)e + t + t * (1.0f - t) * (0.43807325f + t * (-0.23669342f + t * 0.0803073f));
}

static inline float __not_in_flash_func(exp2_fast)(float x)      /* -60 < x < 60 */
{
    const int i = (int)(x + 64.0f) - 64;
    const float t = x - (float)i;
    union { uint32_t u; float f; } v = { .u = (uint32_t)(i + 127) << 23 };
    return v.f * (1.0f + t + t * (1.0f - t) * (-0.30407153f - t * 0.07912522f));
}

static float __not_in_flash_func(run)(in_t *c, float dry)
{
    float x = dry;
    for (int i = 0; i < c->n; i++)
    {
        const eq_band_t *b = &c->s[i];
        float *st = c->z[b->slot];
        const float ic1 = st[0], ic2 = st[1], v3 = x - ic2;
        const float v1 = b->a1 * ic1 + b->a2 * v3;
        const float v2 = ic2 + b->a2 * ic1 + b->a3 * v3;
        st[0] = v1 + v1 - ic1;
        st[1] = v2 + v2 - ic2;
        x = b->m0 * x + b->m1 * v1 + b->m2 * v2;
    }
    if (c->slope > 0.0f || c->gr > 0.001f || c->mk_cur > 0.0001f || c->mk_cur < -0.0001f)    /* compressor (also while it lets go) */
    {
        const float a = (x < 0.0f ? -x : x) * (1.0f / 2147483648.0f) + 1e-9f;
        const float o = 6.0205999f * log2_fast(a) - c->thr + 0.5f * c->knee;    /* dB above the knee start */
        float g = 0.0f;
        if (o > 0.0f) g = c->slope * (o < c->knee ? o * o * c->kq : o - 0.5f * c->knee);
        float r = c->g1;
        if (c->beta > 0.0f)
        {
            c->slow += (r > c->slow ? c->csa : c->csr) * (r - c->slow);
            r -= c->cr * (r - c->beta * c->slow);
        }
        else r -= c->cr * r;
        c->g1 = g > r ? g : r;
        c->gr += c->ca * (c->g1 - c->gr);
        c->mk_cur += s_kmk * (c->mk_t - c->mk_cur);
        x *= exp2_fast(c->mk_cur - 0.16609640f * c->gr);
    }
    if (c->drive)
    {
        float y = (shape(x * c->dg + c->db) - c->d0) * c->dout;
        c->dc += c->kdc * (y - c->dc);
        x = y - c->dc;
    }
    return dry + c->wet * (x - dry);
}

void __not_in_flash_func(fx_process)(float *in2)
{
    const uint32_t m = g_fx_run;
    for (int i = 0; i < FX_INS; i++)
    {
        if (!((m >> i) & 1u)) continue;
        in_t *c = &s_in[i];
        if (c->flags & FX_F_ON) { c->wet += s_fade; if (c->wet > 1.0f) c->wet = 1.0f; }
        else
        {
            c->wet -= s_fade;
            if (c->wet <= 0.0f) { c->wet = c->gr = 0.0f; g_fx_run &= ~(1u << i); continue; }
        }
        in2[i] = run(c, in2[i]);
    }
}

uint32_t __not_in_flash_func(fx_gr)(int in)
{
    const float v = s_in[in].gr * 4.0f;
    return v > 255.0f ? 255u : (uint32_t)v;
}
