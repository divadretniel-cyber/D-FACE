/*
 * fx.c - input effects: settings, storage and RP link (see fx.h, RP2350/fx.c).
 *
 * RP commands:
 *   X i b t ffff gggg qqqq             EQ band b of input i, coded like 'K' (peq.c)
 *   W i f hhhh tttt rrrr aaaa llll mmmm   input i: flags (1 on, 2 low cut, 4 compressor, 8 processed
 *                            inputs on capture 7/8), low cut Hz, threshold 0.01 dB + 0x8000,
 *                            ratio x 100, attack 0.01 ms, release ms, make-up 0.01 dB + 0x8000
 *   Y i c t dd l             input i: compressor type (0 clean, 1 opto, 2 FET), drive character, drive
 *                            0..100, low cut 18 dB/oct
 * Analog-style models: the knobs of the modelled unit are stored (XKEYS); derive() turns them into the
 * bands / parameters above. settings.html has the same mapping for its curve (eqBands()); "eb" in
 * @fx = the bands really in use.
 * The gain reduction comes back in the low byte of the link slots 2/3 (0.25 dB units).
 * Web: @fx -> @X {json}; @fxs <input> <key> <value>; @fxb <input> <band> <type> <freq> <gain> <q>.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "debug.h"
#include "board.h"
#include "fx.h"
#include "settings.h"
#include "bootflag.h"
#include "ipc_shared.h"

#define FX_MAGIC  0x31305846u        /* "FX01" */

typedef struct { uint16_t freq; int16_t gain; uint16_t q; uint8_t type, rsv; } band_t;   /* as peq.c */
typedef struct
{
    uint8_t on, lc, comp, rsv;       /* input processed, low cut, compressor */
    uint16_t lcf;                    /* low cut, Hz */
    int16_t  thr;                    /* 0.01 dB */
    uint16_t ratio;                  /* x 100 */
    uint16_t att;                    /* 0.1 ms */
    uint16_t rel;                    /* ms */
    uint16_t mk;                     /* 0.01 dB */
    band_t b[FX_BANDS];
} in_t;

/* model settings (added 2026-12-19, ver = 1; older records get the defaults) */
enum { V_CTYPE, V_OPR, V_OGN, V_AIN, V_AOUT, V_ARAT, V_AATT, V_AREL, V_EQM, V_PLF, V_PLB, V_PLA, V_PHF, V_PHB, V_PBW,
       V_PAF, V_PHA, V_BHP, V_BLF, V_BLG, V_BMF, V_BMG, V_BHG, V_DRV, V_DCH, V_COUNT };
static const struct { const char *key; int16_t lo, hi, def; } XKEYS[V_COUNT] = {
    { "ctype", 0, 2, 0 },                                              /* clean / opto / FET */
    { "opr", 0, 100, 40 }, { "ogn", 0, 2400, 600 },                    /* opto: peak reduction, gain 0.01 dB */
    { "ain", 0, 4000, 1400 }, { "aout", -4000, 1000, -800 },           /* FET: input, output 0.01 dB */
    { "arat", 0, 3, 0 }, { "aatt", 1, 7, 3 }, { "arel", 1, 7, 5 },     /* 4 8 12 20 : 1, knobs 7 = fastest */
    { "eqm", 0, 2, 0 },                                                /* clean / passive / british */
    { "plf", 0, 3, 2 }, { "plb", 0, 100, 0 }, { "pla", 0, 100, 0 },    /* passive: low freq, boost, cut */
    { "phf", 0, 6, 4 }, { "phb", 0, 100, 0 }, { "pbw", 0, 100, 50 },   /* high freq, boost, bandwidth */
    { "paf", 0, 2, 1 }, { "pha", 0, 100, 0 },                          /* high cut freq, cut */
    { "bhp", 0, 4, 2 }, { "blf", 0, 3, 2 }, { "blg", -1600, 1600, 0 }, /* british: low cut, low shelf */
    { "bmf", 0, 5, 3 }, { "bmg", -1800, 1800, 0 }, { "bhg", -1600, 1600, 0 },
    { "drv", 0, 100, 0 }, { "dch", 0, 1, 1 } };                        /* drive, character 0 FET 1 tube */

typedef struct { uint8_t on, cap, ver, rsv; in_t in[FX_INS]; int16_t x[FX_INS][V_COUNT]; } rec_t;
_Static_assert(sizeof(rec_t) <= 256 - 16, "input effects record too big for its slot");

static rec_t s_fx;
static int s_dirty;
static uint32_t s_dirty_at, s_now;
#define ITEMS    (FX_INS * (FX_BANDS + 1))          /* per input: bands, then the config */
#define ALL      ((1u << ITEMS) - 1u)
#define CFG(i)   (1u << ((i) * (FX_BANDS + 1) + FX_BANDS))
static uint32_t s_send = ALL;
void Ui_FxChanged(void);             /* ui.c: web revision + list row on the display */

static const struct { const char *key; int lo, hi; } KEYS[] = {
    { "on", 0, 1 }, { "lc", 0, 1 }, { "comp", 0, 1 }, { "lcf", 20, 400 }, { "thr", -6000, 0 }, { "ratio", 100, 2000 },
    { "att", 1, 2000 }, { "rel", 10, 2000 }, { "mk", 0, 2400 } };
#define NKEYS ((int)(sizeof(KEYS) / sizeof(KEYS[0])))

static int get(const in_t *p, int k)
{
    switch (k)
    {
        case 0: return p->on;   case 1: return p->lc;    case 2: return p->comp;
        case 3: return p->lcf;  case 4: return p->thr;   case 5: return p->ratio;
        case 6: return p->att;  case 7: return p->rel;   default: return p->mk;
    }
}
static void set(in_t *p, int k, int v)
{
    switch (k)
    {
        case 0: p->on = (uint8_t)v; break;    case 1: p->lc = (uint8_t)v; break;    case 2: p->comp = (uint8_t)v; break;
        case 3: p->lcf = (uint16_t)v; break;  case 4: p->thr = (int16_t)v; break;   case 5: p->ratio = (uint16_t)v; break;
        case 6: p->att = (uint16_t)v; break;  case 7: p->rel = (uint16_t)v; break;  default: p->mk = (uint16_t)v; break;
    }
}

/* off, but both inputs carry a gentle voice setting, so the display switch does something useful
 * before the web page was ever opened (= "Voice light" in settings.html) */
static void defaults(void)
{
    static const in_t d = { 1, 1, 1, 0, 80, -2400, 250, 100, 120, 400,
                            { { 250, -200, 1000, 1, 0 }, { 3500, 200, 800, 1, 0 }, { 10000, 200, 700, 3, 0 }, { 1000, 0, 1000, 0, 0 } } };
    memset(&s_fx, 0, sizeof(s_fx));
    for (int i = 0; i < FX_INS; i++) s_fx.in[i] = d;
}
static void defaults_x(void)
{
    s_fx.ver = 1;
    for (int i = 0; i < FX_INS; i++) for (int k = 0; k < V_COUNT; k++) s_fx.x[i][k] = XKEYS[k].def;
}

/* what the RP gets for input i */
typedef struct { band_t b[FX_BANDS]; int lc, lc18, lcf, thr, ratio, att, rel, mk; } eff_t;   /* att 0.01 ms */
static void derive(int i, eff_t *e)
{
    const in_t *p = &s_fx.in[i];
    const int16_t *v = s_fx.x[i];
    e->lc = p->lc; e->lcf = p->lcf; e->lc18 = 0;
    memcpy(e->b, p->b, sizeof(e->b));
    if (v[V_EQM] == 1)                   /* passive tube EQ: separate, interacting low boost and cut */
    {
        static const uint16_t LF[4] = { 20, 30, 60, 100 }, HF[7] = { 3000, 4000, 5000, 8000, 10000, 12000, 16000 },
                              AF[3] = { 5000, 10000, 20000 };
        const int lf = LF[v[V_PLF]];
        e->b[0] = (band_t){ (uint16_t)(lf * 3 / 2), (int16_t)(v[V_PLB] * 27 / 2), 500, (uint8_t)(v[V_PLB] ? 2 : 0), 0 };
        e->b[1] = (band_t){ (uint16_t)(lf * 7 / 2), (int16_t)-(v[V_PLA] * 35 * (200 - v[V_PLB]) / 400), 500,
                            (uint8_t)(v[V_PLA] ? 2 : 0), 0 };
        e->b[2] = (band_t){ HF[v[V_PHF]], (int16_t)(v[V_PHB] * (1800 - 8 * v[V_PBW]) / 100),
                            (uint16_t)(1600 - 11 * v[V_PBW]), (uint8_t)(v[V_PHB] ? 1 : 0), 0 };
        e->b[3] = (band_t){ (uint16_t)(AF[v[V_PAF]] * 7 / 10), (int16_t)-(v[V_PHA] * 16), 500,
                            (uint8_t)(v[V_PHA] ? 3 : 0), 0 };
    }
    else if (v[V_EQM] == 2)              /* british: stepped, 18 dB/oct low cut, mid gets narrower with gain */
    {
        static const uint16_t HP[5] = { 50, 50, 80, 160, 300 }, LF[4] = { 35, 60, 110, 220 },
                              MF[6] = { 360, 700, 1600, 3200, 4800, 7200 };
        const int mg = v[V_BMG], am = mg < 0 ? -mg : mg;
        e->lc = v[V_BHP] != 0; e->lc18 = 1; e->lcf = HP[v[V_BHP]];
        e->b[0] = (band_t){ (uint16_t)(LF[v[V_BLF]] * 7 / 5), v[V_BLG], 900, (uint8_t)(v[V_BLG] ? 2 : 0), 0 };
        e->b[1] = (band_t){ MF[v[V_BMF]], (int16_t)mg, (uint16_t)(600 + am / 3), (uint8_t)(mg ? 1 : 0), 0 };
        e->b[2] = (band_t){ 8000, v[V_BHG], 600, (uint8_t)(v[V_BHG] ? 3 : 0), 0 };
        e->b[3] = (band_t){ 1000, 0, 1000, 0, 0 };
    }
    e->thr = p->thr; e->ratio = p->ratio; e->att = p->att * 10; e->rel = p->rel; e->mk = p->mk;
    if (v[V_CTYPE] == 1)                 /* opto: one knob moves the threshold, fixed timing */
    {
        e->thr = 1000 - 60 * v[V_OPR]; e->ratio = 400; e->att = 1000; e->rel = 60; e->mk = v[V_OGN];
    }
    else if (v[V_CTYPE] == 2)            /* FET: input gain into a fixed threshold, higher for higher ratios */
    {
        static const uint16_t R[4] = { 400, 800, 1200, 2000 };
        static const int16_t T[4] = { -1200, -1000, -900, -800 };
        static const uint8_t A[7] = { 80, 43, 23, 13, 7, 4, 2 };
        static const uint16_t L[7] = { 1100, 650, 390, 230, 140, 84, 50 };
        e->thr = T[v[V_ARAT]] - v[V_AIN]; e->ratio = R[v[V_ARAT]];
        e->att = A[v[V_AATT] - 1]; e->rel = L[v[V_AREL] - 1];
        e->mk = v[V_AIN] + v[V_AOUT];
    }
}

static int band_ok(long t, long f, long g, long q)
{
    return t >= 0 && t <= 3 && f >= 10 && f <= 24000 && g >= -1800 && g <= 1800 && q >= 100 && q <= 20000;
}

static int valid(void)
{
    if (s_fx.on > 1 || s_fx.cap > 1) return 0;
    if (s_fx.ver != 1) defaults_x();                             /* record from before the models */
    for (int i = 0; i < FX_INS; i++)
    {
        for (int k = 0; k < V_COUNT; k++) if (s_fx.x[i][k] < XKEYS[k].lo || s_fx.x[i][k] > XKEYS[k].hi) return 0;
        for (int k = 0; k < NKEYS; k++)
        {
            int v = get(&s_fx.in[i], k);
            if (v < KEYS[k].lo || v > KEYS[k].hi) return 0;
        }
        for (int b = 0; b < FX_BANDS; b++)
        {
            const band_t *q = &s_fx.in[i].b[b];
            if (!band_ok(q->type, q->freq, q->gain, q->q)) return 0;
        }
    }
    return 1;
}

void Fx_Init(void)
{
    if (Rec_Load(FX_ADDR, 256u, FX_MAGIC, &s_fx, sizeof(s_fx)) != 0 || !valid()) { defaults(); defaults_x(); }
    s_send = ALL;
}

static void changed(uint32_t items)
{
    s_send |= items;
    s_dirty = 1;
    s_dirty_at = s_now;
    Ui_FxChanged();
}

int Fx_On(void) { return s_fx.on; }
void Fx_Toggle(void) { s_fx.on = !s_fx.on; changed(CFG(0) | CFG(1)); }

int Fx_ActiveInputs(void)
{
    int n = 0;
    if (s_fx.on) for (int i = 0; i < FX_INS; i++) n += s_fx.in[i].on != 0;
    return n;
}

int Fx_Gr(int in)
{
    if (!s_fx.on || !s_fx.in[in].on || SHM.magic != IPC_MAGIC || SHM.tdm_state != TDM_RUNNING || SHM.link_test) return 0;
    return (int)((SHM.tdm_last_rx[2 + in] & 0xFFu) * 10u / 4u);
}

static void put(const char *s) { while (*s) RPLink_PutChar((uint8_t)*s++); }

void Fx_Tick(uint32_t now)
{
    static uint32_t next_refresh, next_send;
    static int rr;
    s_now = now;
    if (s_dirty && (int32_t)(now - s_dirty_at) >= 2000)          /* save 2 s after the last change */
    {
        s_dirty = 0;
        Rec_Save(FX_ADDR, 256u, FX_MAGIC, &s_fx, sizeof(s_fx));
    }
    if (SHM.magic != IPC_MAGIC || SHM.tdm_state != TDM_RUNNING) { s_send = ALL; return; }
    if ((int32_t)(now - next_refresh) >= 0)                      /* slow refresh (RP restart) */
    {
        next_refresh = now + 200;
        s_send |= 1u << rr;
        rr = (rr + 1) % ITEMS;
    }
    if (!s_send || (int32_t)(now - next_send) < 0) return;
    next_send = now + 6;                                         /* the longest command takes 2.4 ms on the UART */
    int it = 0;
    while (!((s_send >> it) & 1u)) it++;
    s_send &= ~(1u << it);
    const int i = it / (FX_BANDS + 1), k = it % (FX_BANDS + 1);
    const in_t *p = &s_fx.in[i];
    char b[48];
    eff_t e;
    derive(i, &e);
    if (k < FX_BANDS)
    {
        const band_t *q = &e.b[k];
        snprintf(b, sizeof(b), "X%X%X%X%04X%04X%04X", i, k, q->type, q->freq, (unsigned)(q->gain + 32768) & 0xFFFFu, q->q);
    }
    else
    {
        unsigned fl = (s_fx.on && p->on ? 1u : 0u) | (e.lc ? 2u : 0u) | (p->comp ? 4u : 0u) | (s_fx.cap ? 8u : 0u);
        snprintf(b, sizeof(b), "Y%X%X%X%02X%XW%X%X%04X%04X%04X%04X%04X%04X", i, s_fx.x[i][V_CTYPE], s_fx.x[i][V_DCH],
                 s_fx.x[i][V_DRV], e.lc18, i, fl, e.lcf, (unsigned)(e.thr + 32768) & 0xFFFFu, e.ratio, e.att, e.rel,
                 (unsigned)(e.mk + 32768) & 0xFFFFu);
    }
    put(b);
}

/* ---------------- web page ---------------- */
int Fx_WebGet(char *b, int n)
{
    int o = 0;
#define J(...) do { if (o < n) o += snprintf(b + o, (size_t)(n - o), __VA_ARGS__); } while (0)
    J("{\"on\":%d,\"cap\":%d,\"rate\":%lu,\"in\":[", s_fx.on, s_fx.cap,
      (unsigned long)(SHM.magic == IPC_MAGIC ? SHM.sample_rate : 0));
    for (int i = 0; i < FX_INS; i++)
    {
        J(i ? ",{" : "{");
        for (int k = 0; k < NKEYS; k++) J("\"%s\":%d,", KEYS[k].key, get(&s_fx.in[i], k));
        for (int k = 0; k < V_COUNT; k++) J("\"%s\":%d,", XKEYS[k].key, s_fx.x[i][k]);
        eff_t e;
        derive(i, &e);
        J("\"eb\":[");
        for (int k = 0; k < FX_BANDS; k++) J("%s[%u,%u,%d,%u]", k ? "," : "", e.b[k].type, e.b[k].freq, e.b[k].gain, e.b[k].q);
        J("],\"b\":[");
        for (int k = 0; k < FX_BANDS; k++)
        {
            const band_t *q = &s_fx.in[i].b[k];
            J("%s[%u,%u,%d,%u]", k ? "," : "", q->type, q->freq, q->gain, q->q);
        }
        J("]}");
    }
    J("]}");
#undef J
    return o < n ? o : -1;
}

static long num(const char *s, int *ok) { char *e; long v = strtol(s, &e, 10); if (*e) *ok = 0; return v; }

int Fx_WebCmd(int nt, char **tok)
{
    int ok = 1;
    if (!strcmp(tok[0], "fxs") && nt >= 4)       /* fxs input key value; input is ignored for master / cap */
    {
        long i = num(tok[1], &ok), v = num(tok[3], &ok);
        if (!ok || i < 0 || i >= FX_INS) return -2;
        if (!strcmp(tok[2], "master")) { s_fx.on = v != 0; changed(CFG(0) | CFG(1)); return 0; }
        if (!strcmp(tok[2], "cap")) { s_fx.cap = v != 0; changed(CFG(0) | CFG(1)); return 0; }
        for (int k = 0; k < NKEYS; k++)
            if (!strcmp(tok[2], KEYS[k].key))
            {
                if (v < KEYS[k].lo || v > KEYS[k].hi) return -2;
                set(&s_fx.in[i], k, (int)v);
                changed(CFG(i));
                return 0;
            }
        for (int k = 0; k < V_COUNT; k++)
            if (!strcmp(tok[2], XKEYS[k].key))
            {
                if (v < XKEYS[k].lo || v > XKEYS[k].hi) return -2;
                s_fx.x[i][k] = (int16_t)v;
                changed(((1u << (FX_BANDS + 1)) - 1u) << (i * (FX_BANDS + 1)));   /* bands + config */
                return 0;
            }
        return -2;
    }
    if (!strcmp(tok[0], "fxb") && nt >= 7)       /* fxb input band type freq gain(0.01 dB) q(x1000) */
    {
        long i = num(tok[1], &ok), k = num(tok[2], &ok), t = num(tok[3], &ok), f = num(tok[4], &ok),
             g = num(tok[5], &ok), q = num(tok[6], &ok);
        if (!ok || i < 0 || i >= FX_INS || k < 0 || k >= FX_BANDS || !band_ok(t, f, g, q)) return -2;
        band_t *b = &s_fx.in[i].b[k];
        b->type = (uint8_t)t; b->freq = (uint16_t)f; b->gain = (int16_t)g; b->q = (uint16_t)q;
        changed(1u << (i * (FX_BANDS + 1) + k));
        return 0;
    }
    return -1;
}
