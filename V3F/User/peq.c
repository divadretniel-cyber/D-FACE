/*
 * peq.c - parametric EQ settings, storage and RP link (see peq.h, RP2350/eq.c).
 *
 * RP commands (same link as the monitor mix 'P' / filters 'Q'):
 *   K s b t ffff gggg qqqq   band b of set s: type t (0 off, 1 peak, 2 low shelf, 3 high shelf),
 *                            freq Hz, gain 0.01 dB + 0x8000, Q x 1000
 *   J s o mmm pppp           set s on/off, output mask (bit 0-5 Line 1-6, 8-11 AES 1-4), preamp
 *                            0.01 dB + 0x8000
 * The RP limits the processed channels (EQ_MAX_CH_*); the same rule is applied here for the page.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "debug.h"
#include "board.h"
#include "peq.h"
#include "fx.h"
#include "settings.h"
#include "bootflag.h"
#include "ipc_shared.h"

#define PEQ_MAGIC      0x31514550u   /* "PEQ1" */
#define PEQP_MAGIC     0x31505150u   /* "PQP1" */
#define MAX_CH_96K     4             /* = RP2350/eq.h EQ_MAX_CH_96K */
#define MAX_CH_48K     9

typedef struct { uint16_t freq; int16_t gain; uint16_t q; uint8_t type, rsv; } band_t;   /* gain 0.01 dB, q x1000 */
typedef struct { uint8_t on, act; uint16_t mask; int16_t pre; uint16_t rsv2; band_t b[PEQ_BANDS]; } set_t;
/* act: preset k + 1 whose curve is loaded unchanged (0 = none / edited since) - was a reserved 0 byte */
typedef struct { set_t s[PEQ_SETS]; } rec_t;
typedef struct { char name[16]; int16_t pre; uint8_t used, rsv; band_t b[PEQ_BANDS]; } preset_t;
typedef struct { preset_t p[PEQ_SETS][PEQ_PRESETS]; } presets_t;

static rec_t s_eq;
static presets_t s_pre;
static int s_dirty;
static uint32_t s_dirty_at, s_now;
static uint32_t s_send_dirty;        /* bit i: item i (set s: 13 s + band, 13 s + 12 = config) */
void Ui_BumpRev(void);               /* ui.c: web page revision (live sync) */
static int update_hr(int s);         /* gain staging (below) */

static void defaults(void)
{
    memset(&s_eq, 0, sizeof(s_eq));
    static const uint16_t f[PEQ_BANDS] = { 40, 63, 100, 160, 250, 400, 630, 1000, 2000, 4000, 8000, 12000 };
    for (int s = 0; s < PEQ_SETS; s++)
        for (int i = 0; i < PEQ_BANDS; i++) { s_eq.s[s].b[i].freq = f[i]; s_eq.s[s].b[i].q = 1000; }
    s_eq.s[0].mask = 0x003;          /* Line 1/2 */
}

static int valid(void)
{
    for (int s = 0; s < PEQ_SETS; s++)
        for (int i = 0; i < PEQ_BANDS; i++)
        {
            const band_t *b = &s_eq.s[s].b[i];
            if (b->type > 3 || b->freq < 10 || b->freq > 24000 || b->q < 100 || b->q > 20000 ||
                b->gain < -3000 || b->gain > 3000) return 0;
        }
    return 1;
}

void Peq_Init(void)
{
    if (Rec_Load(PEQ_ADDR, 256u, PEQ_MAGIC, &s_eq, sizeof(s_eq)) != 0 || !valid()) defaults();
    if (Rec_Load(PEQ_PRESET_ADDR, 1024u, PEQP_MAGIC, &s_pre, sizeof(s_pre)) != 0) memset(&s_pre, 0, sizeof(s_pre));
    for (int s = 0; s < PEQ_SETS; s++)
    {
        update_hr(s);
        for (int k = 0; k < PEQ_PRESETS; k++) s_pre.p[s][k].name[15] = 0;
        uint8_t a = s_eq.s[s].act;
        if (a > PEQ_PRESETS || (a && !s_pre.p[s][a - 1].used)) s_eq.s[s].act = 0;
    }
    s_send_dirty = (1u << (13 * PEQ_SETS)) - 1u;
}

/* ---- gain staging: the EQ input is lowered by the curve's largest boost (rounded up to the DAC's
 * 0.5 dB step) and the RP gives the same amount back after the EQ (DAC attenuator / AES gain), so
 * boosts never clip in the digital path and the level stays as set. RBJ magnitudes = the RP's SVFs. */
#include <math.h>
static int16_t s_hr[PEQ_SETS];       /* 0.01 dB, multiple of 50 */
static uint32_t s_hr_rate;

static float max_boost_db(const set_t *st, float fs)
{
    float c[PEQ_BANDS][5], fx[PEQ_BANDS];
    int n = 0;
    for (int i = 0; i < PEQ_BANDS; i++)
    {
        const band_t *b = &st->b[i];
        if (!b->type) continue;
        float f = (float)b->freq > 0.45f * fs ? 0.45f * fs : (float)b->freq;
        float A = powf(10.0f, (float)b->gain / 4000.0f), w0 = 6.2831853f * f / fs, cw = cosf(w0);
        float al = sinf(w0) / (2.0f * (float)b->q / 1000.0f), b0, b1, b2, a0, a1, a2;
        if (b->type == 1) { b0 = 1 + al * A; b1 = -2 * cw; b2 = 1 - al * A; a0 = 1 + al / A; a1 = -2 * cw; a2 = 1 - al / A; }
        else
        {
            float sg = b->type == 2 ? 1.0f : -1.0f, sA = 2.0f * sqrtf(A) * al;
            b0 = A * ((A + 1) - sg * (A - 1) * cw + sA); b1 = 2 * sg * A * ((A - 1) - sg * (A + 1) * cw);
            b2 = A * ((A + 1) - sg * (A - 1) * cw - sA); a0 = (A + 1) + sg * (A - 1) * cw + sA;
            a1 = -2 * sg * ((A - 1) + sg * (A + 1) * cw); a2 = (A + 1) + sg * (A - 1) * cw - sA;
        }
        c[n][0] = b0 / a0; c[n][1] = b1 / a0; c[n][2] = b2 / a0; c[n][3] = a1 / a0; c[n][4] = a2 / a0;
        fx[n] = f; n++;
    }
    if (!n) return 0.0f;
    float mx = 0.0f;
    for (int i = 0; i < 160 + n; i++)                     /* log grid 20 Hz..20 kHz + the band frequencies */
    {
        float f = i < 160 ? 20.0f * powf(1000.0f, (float)i / 159.0f) : fx[i - 160];
        if (f > 0.45f * fs) f = 0.45f * fs;
        float w = 6.2831853f * f / fs, c1 = cosf(w), s1 = sinf(w), c2 = cosf(2 * w), s2 = sinf(2 * w), prod = 1.0f;
        for (int k = 0; k < n; k++)
        {
            float nr = c[k][0] + c[k][1] * c1 + c[k][2] * c2, ni = -(c[k][1] * s1 + c[k][2] * s2);
            float dr = 1 + c[k][3] * c1 + c[k][4] * c2, di = -(c[k][3] * s1 + c[k][4] * s2);
            prod *= (nr * nr + ni * ni) / (dr * dr + di * di + 1e-30f);
        }
        float db = 10.0f * log10f(prod + 1e-30f);
        if (db > mx) mx = db;
    }
    return mx;
}

/* recompute set s; returns 1 if the gain staging changed */
static int update_hr(int s)
{
    float fs = (SHM.magic == IPC_MAGIC && SHM.sample_rate) ? (float)SHM.sample_rate : 48000.0f;
    float mx = max_boost_db(&s_eq.s[s], fs);
    if (mx > 24.0f) mx = 24.0f;
    int16_t h = (int16_t)(ceilf(mx * 2.0f - 0.001f) * 50.0f);
    if (h < 0) h = 0;
    if (h == s_hr[s]) return 0;
    s_hr[s] = h;
    return 1;
}

static void changed(uint32_t items)
{
    for (int st = 0; st < PEQ_SETS; st++)                    /* bands of a set changed: new staging */
        if ((items >> (13 * st)) & 0xFFFu)
            if (update_hr(st)) items |= 1u << (13 * st + 12);
    s_send_dirty |= items;
    s_dirty = 1;
    s_dirty_at = s_now;
    Ui_BumpRev();
}

int Peq_On(int set) { return set >= 0 && set < PEQ_SETS && s_eq.s[set].on; }
int Peq_Active(int set) { return (set >= 0 && set < PEQ_SETS) ? (int)s_eq.s[set].act - 1 : -1; }

const char *Peq_PresetName(int set, int k)
{
    if (set < 0 || set >= PEQ_SETS || k < 0 || k >= PEQ_PRESETS || !s_pre.p[set][k].used) return 0;
    return s_pre.p[set][k].name;
}

int Peq_PresetLoad(int set, int k)
{
    if (!Peq_PresetName(set, k)) return -1;
    const preset_t *p = &s_pre.p[set][k];
    s_eq.s[set].pre = p->pre;
    memcpy(s_eq.s[set].b, p->b, sizeof(p->b));
    s_eq.s[set].act = (uint8_t)(k + 1);
    changed(((1u << 13) - 1u) << (13 * set));
    return 0;
}

void Peq_Toggle(int set)
{
    if (set < 0 || set >= PEQ_SETS) return;
    s_eq.s[set].on = !s_eq.s[set].on;
    changed(1u << (13 * set + 12));
}

/* channel limit (same rule as the RP): phones first, then Line 1-6, then AES 1-4 (2 each) */
/* active input effects take channels: one each, three for both at 96 kHz (RP2350/fx.h) */
static int limit(void)
{
    const int r96 = SHM.magic == IPC_MAGIC && SHM.sample_rate > 48000u, n = Fx_ActiveInputs();
    return (r96 ? MAX_CH_96K : MAX_CH_48K) - n - (r96 && n >= 2);
}
static uint32_t eff_mask(int *hp_ok)
{
    int left = limit(), hp = s_eq.s[1].on && left >= 2;
    if (hp) left -= 2;
    uint32_t m = 0, req = s_eq.s[0].mask;
    if (s_eq.s[0].on)
    {
        for (int k = 0; k < 6; k++) if (((req >> k) & 1u) && left >= 1) { m |= 1u << k; left--; }
        for (int k = 0; k < 4; k++) if (((req >> (8 + k)) & 1u) && left >= 2) { m |= 1u << (8 + k); left -= 2; }
    }
    if (hp_ok) *hp_ok = hp;
    return m;
}

static void put(const char *s) { while (*s) RPLink_PutChar((uint8_t)*s++); }

void Peq_Tick(uint32_t now)
{
    static uint32_t next_refresh;
    static int rr;
    s_now = now;
    if (SHM.magic == IPC_MAGIC && SHM.sample_rate && SHM.sample_rate != s_hr_rate)   /* curve near Nyquist */
    {
        s_hr_rate = SHM.sample_rate;
        for (int st = 0; st < PEQ_SETS; st++) if (update_hr(st)) s_send_dirty |= 1u << (13 * st + 12);
    }
    if (s_dirty && (int32_t)(now - s_dirty_at) >= 2000)          /* save 2 s after the last change */
    {
        s_dirty = 0;
        Rec_Save(PEQ_ADDR, 256u, PEQ_MAGIC, &s_eq, sizeof(s_eq));
    }
    if (SHM.magic != IPC_MAGIC || SHM.tdm_state != TDM_RUNNING) { s_send_dirty = (1u << (13 * PEQ_SETS)) - 1u; return; }
    if ((int32_t)(now - next_refresh) >= 0)                      /* slow refresh (RP restart) */
    {
        next_refresh = now + 100;
        s_send_dirty |= 1u << rr;
        rr = (rr + 1) % (13 * PEQ_SETS);
    }
    static uint32_t next_send;                                   /* <= 1 item / 2 ms: ~8 kB/s on the UART */
    if (!s_send_dirty || (int32_t)(now - next_send) < 0) return;
    next_send = now + 2;
    int i = 0;
    while (!((s_send_dirty >> i) & 1u)) i++;
    s_send_dirty &= ~(1u << i);
    int set = i / 13, k = i % 13;
    char b[20];
    const set_t *st = &s_eq.s[set];
    if (k < 12)
    {
        const band_t *q = &st->b[k];
        snprintf(b, sizeof(b), "K%X%X%X%04X%04X%04X", set, k, q->type, q->freq,
                 (unsigned)(q->gain + 32768) & 0xFFFFu, q->q);
    }
    else
    {
        int pre = st->pre - s_hr[set];                                /* manual preamp + gain staging */
        snprintf(b, sizeof(b), "J%X%X%03X%04X%04X", set, st->on ? 1 : 0, set ? 0u : (unsigned)(st->mask & 0xF3Fu),
                 (unsigned)(pre + 32768) & 0xFFFFu, (unsigned)s_hr[set]);
    }
    put(b);
}

/* ---------------- web page ---------------- */
static int jstr(char *b, int n, const char *s)   /* JSON string (names are sanitised on save) */
{
    return snprintf(b, (size_t)n, "\"%s\"", s);
}

int Peq_WebGet(char *b, int n)
{
    int o = 0, hp_ok;
#define J(...) do { if (o < n) o += snprintf(b + o, (size_t)(n - o), __VA_ARGS__); } while (0)
    uint32_t eff = eff_mask(&hp_ok);
    J("{\"lim\":%d,\"rate\":%lu,\"eff\":%lu,\"hpok\":%d,\"act\":[%d,%d],\"hr\":[%d,%d],\"sets\":[", limit(),
      (unsigned long)(SHM.magic == IPC_MAGIC ? SHM.sample_rate : 0), (unsigned long)eff, hp_ok,
      Peq_Active(0), Peq_Active(1), s_hr[0], s_hr[1]);
    for (int s = 0; s < PEQ_SETS; s++)
    {
        const set_t *st = &s_eq.s[s];
        J("%s{\"on\":%d,\"mask\":%u,\"pre\":%d,\"b\":[", s ? "," : "", st->on, st->mask, st->pre);
        for (int i = 0; i < PEQ_BANDS; i++)
        {
            const band_t *q = &st->b[i];
            J("%s[%u,%u,%d,%u]", i ? "," : "", q->type, q->freq, q->gain, q->q);
        }
        J("]}");
    }
    J("],\"presets\":[");
    for (int s = 0; s < PEQ_SETS; s++)
    {
        J("%s[", s ? "," : "");
        for (int k = 0; k < PEQ_PRESETS; k++)
        {
            J("%s", k ? "," : "");
            if (o < n) o += jstr(b + o, n - o, s_pre.p[s][k].used ? s_pre.p[s][k].name : "");
        }
        J("]");
    }
    J("]}");
#undef J
    return o < n ? o : -1;
}

static long num(const char *s, int *ok) { char *e; long v = strtol(s, &e, 10); if (*e) *ok = 0; return v; }

int Peq_WebCmd(int nt, char **tok)
{
    int ok = 1;
    if (!strcmp(tok[0], "eqb") && nt >= 7)       /* eqb set band type freq gain(0.01 dB) q(x1000) */
    {
        long s = num(tok[1], &ok), i = num(tok[2], &ok), t = num(tok[3], &ok), f = num(tok[4], &ok),
             g = num(tok[5], &ok), q = num(tok[6], &ok);
        if (!ok || s < 0 || s >= PEQ_SETS || i < 0 || i >= PEQ_BANDS || t < 0 || t > 3 ||
            f < 10 || f > 24000 || g < -3000 || g > 3000 || q < 100 || q > 20000) return -2;
        band_t *b = &s_eq.s[s].b[i];
        if (b->type != t || b->freq != f || b->gain != g || b->q != q) s_eq.s[s].act = 0;   /* edited */
        b->type = (uint8_t)t; b->freq = (uint16_t)f; b->gain = (int16_t)g; b->q = (uint16_t)q;
        changed(1u << (13 * s + i));
        return 0;
    }
    if (!strcmp(tok[0], "eqc") && nt >= 5)       /* eqc set on mask pre(0.01 dB, <= 0) */
    {
        long s = num(tok[1], &ok), on = num(tok[2], &ok), m = num(tok[3], &ok), p = num(tok[4], &ok);
        if (!ok || s < 0 || s >= PEQ_SETS || p < -3000 || p > 0) return -2;
        set_t *st = &s_eq.s[s];
        st->on = on != 0;
        if (s == 0) st->mask = (uint16_t)(m & 0xF3F);
        if (st->pre != p) st->act = 0;                           /* preamp is part of a preset */
        st->pre = (int16_t)p;
        changed(1u << (13 * s + 12));
        return 0;
    }
    if (!strcmp(tok[0], "eqp") && nt >= 4)       /* eqp save|load|del set slot [name] */
    {
        long s = num(tok[2], &ok), k = num(tok[3], &ok);
        if (!ok || s < 0 || s >= PEQ_SETS || k < 0 || k >= PEQ_PRESETS) return -2;
        preset_t *p = &s_pre.p[s][k];
        if (!strcmp(tok[1], "save"))
        {
            memset(p, 0, sizeof(*p));
            const char *nm = nt >= 5 ? tok[4] : "Preset";
            int j = 0;
            for (; *nm && j < 15; nm++)              /* '_' = space; keep JSON-safe characters only */
            {
                char c = *nm == '_' ? ' ' : *nm;
                if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                    c == ' ' || c == '-' || c == '.' || c == '+' || c == '(' || c == ')') p->name[j++] = c;
            }
            p->used = 1;
            p->pre = s_eq.s[s].pre;
            memcpy(p->b, s_eq.s[s].b, sizeof(p->b));
            s_eq.s[s].act = (uint8_t)(k + 1);                     /* the curve is now this preset */
            s_dirty = 1; s_dirty_at = s_now;
        }
        else if (!strcmp(tok[1], "load")) return Peq_PresetLoad((int)s, (int)k) ? -2 : 0;
        else if (!strcmp(tok[1], "del"))
        {
            memset(p, 0, sizeof(*p));
            if (s_eq.s[s].act == k + 1) { s_eq.s[s].act = 0; s_dirty = 1; s_dirty_at = s_now; }
        }
        else return -2;
        Rec_Save(PEQ_PRESET_ADDR, 1024u, PEQP_MAGIC, &s_pre, sizeof(s_pre));
        Ui_BumpRev();
        return 0;
    }
    return -1;
}
