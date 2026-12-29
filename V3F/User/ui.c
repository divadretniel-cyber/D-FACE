/*
 * ui.c - front-panel UI (see ui.h). Layout/colours from USB_Test/vu_meter_ui_spec.md
 * sections 1-3, 7 and 12 (themes), and display.c's Settings list, native landscape 280x240.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "debug.h"
#include "front.h"
#include "board.h"
#include "ui.h"
#include "font_aa4.h"
#include "settings.h"
#include "ipc_shared.h"
#include "peq.h"
#include "fx.h"

/* ======================= themes (USB_Test display.c, spec section 12) ======================= */
#define N_SEG 20

typedef struct {
    uint16_t bg, active, dim, title, label, divider, card_stroke, track;
    uint16_t lut_lit[N_SEG], lut_dim[N_SEG];
} theme_t;

static const theme_t THEMES[] = {
    {   /* Dark */
        0x0000, 0xFFFF, 0x7BEF, 0xEF9E, 0x8C94, 0x2145, 0x2146, 0x18E4,
        { 0x1407, 0x1448, 0x1C88, 0x1CC9, 0x1CE9, 0x1D29, 0x1D6A, 0x1DAA, 0x25CB, 0x260B,
          0x362A, 0x5609, 0x75E7, 0x95C5, 0xBDC3, 0xDDA1, 0xED21, 0xEC43, 0xEB65, 0xEA87 },
        { 0x00A1, 0x00A1, 0x00A1, 0x00C1, 0x00C1, 0x00C1, 0x00E1, 0x00E1, 0x00E1, 0x00E1,
          0x08E1, 0x08E1, 0x10E1, 0x18E0, 0x18E0, 0x20E0, 0x20C0, 0x20A0, 0x2080, 0x2061 },
    },
    {   /* Cyan (VFD) */
        0x0000, 0xCFFF, 0x1ACB, 0x67FF, 0x3CD4, 0x11A7, 0x1AEC, 0x0945,
        { 0x0A6E, 0x0ACF, 0x0B31, 0x0B92, 0x0BD3, 0x0C34, 0x0C96, 0x0CD7, 0x0538, 0x0599,
          0x1DB8, 0x3DB4, 0x65AF, 0x8DAB, 0xB5A7, 0xD583, 0xED21, 0xEC43, 0xEB65, 0xEA87 },
        { 0x0062, 0x0062, 0x0082, 0x0082, 0x00A3, 0x00A3, 0x00A3, 0x00C3, 0x00C4, 0x00E4,
          0x00E3, 0x08E3, 0x10E2, 0x10E1, 0x18E1, 0x20E0, 0x20C0, 0x20A0, 0x2080, 0x2061 },
    },
    {   /* Amber (VFD) */
        0x0000, 0xFF99, 0x5A43, 0xFE6C, 0xA449, 0x3942, 0x6283, 0x2901,
        { 0x8182, 0x89C2, 0x99E2, 0xAA22, 0xB262, 0xC2A2, 0xCAC2, 0xDB02, 0xE342, 0xF382,
          0xFBC2, 0xFC42, 0xFCC2, 0xFD22, 0xFDA2, 0xFE22, 0xFDC3, 0xF4C4, 0xF3A6, 0xF2A7 },
        { 0x1040, 0x1040, 0x1840, 0x1840, 0x1860, 0x1860, 0x2060, 0x2080, 0x2080, 0x2080,
          0x28A0, 0x28A0, 0x28C0, 0x28C0, 0x28E0, 0x2900, 0x28E0, 0x20C0, 0x2081, 0x2061 },
    },
    {   /* Light */
        0xF7BE, 0x0841, 0x6B90, 0x10C3, 0x8C73, 0xDEDB, 0xD69B, 0xE75D,
        { 0x1407, 0x1448, 0x1C88, 0x1CC9, 0x1CE9, 0x1D29, 0x1D6A, 0x1DAA, 0x25CB, 0x260B,
          0x362A, 0x5609, 0x75E7, 0x95C5, 0xBDC3, 0xDDA1, 0xED21, 0xEC43, 0xEB65, 0xEA87 },
        { 0xDF3C, 0xDF3C, 0xDF5C, 0xDF5C, 0xDF5C, 0xDF5C, 0xDF5C, 0xDF7C, 0xDF7C, 0xDF7C,
          0xDF7C, 0xE77C, 0xE77B, 0xEF7B, 0xEF7B, 0xF77B, 0xF75B, 0xF73B, 0xF73B, 0xF71C },
    },
    {   /* Synth(wave) */
        0x1045, 0xCFFF, 0x7B53, 0x5FBE, 0x9C78, 0x28C9, 0x4970, 0x1866,
        { 0x404C, 0x504D, 0x606E, 0x708F, 0x80AF, 0x90B0, 0xA0D1, 0xA8F2, 0xB912, 0xC913,
          0xD992, 0xDA4F, 0xDB0C, 0xE3A8, 0xE465, 0xED22, 0xED21, 0xEC43, 0xEB65, 0xEA87 },
        { 0x1846, 0x2047, 0x2047, 0x2067, 0x2867, 0x2867, 0x2867, 0x2867, 0x3067, 0x3068,
          0x3087, 0x30A7, 0x30C6, 0x30E6, 0x3905, 0x3925, 0x3925, 0x38E5, 0x38C5, 0x38A6 },
    },
};
#define THEME_COUNT ((int)(sizeof(THEMES) / sizeof(THEMES[0])))
static const char *const THEME_NAMES[THEME_COUNT] = { "Dark", "Cyan", "Amber", "Light", "Synth" };

static const theme_t *T = &THEMES[0];
static int s_theme;
#define COL_BG          (T->bg)
#define COL_ACTIVE      (T->active)
#define COL_DIM         (T->dim)
#define COL_TITLE       (T->title)
#define COL_LABEL       (T->label)
#define COL_DIVIDER     (T->divider)
#define COL_CARD_STROKE (T->card_stroke)
#define COL_TRACK       (T->track)
#define LUT_LIT         (T->lut_lit)
#define LUT_DIM         (T->lut_dim)
#define COL_CLIP        (T->lut_lit[N_SEG - 1])

/* ======================= layout (spec section 2) ======================= */
#define TITLE_Y      8
#define MARGIN_X     20
#define CARD_X       14
#define CARD_W       252
#define CARD_R       12
#define CARD_STROKE  2
#define CARD_PAD     12
#define METER_CARD_Y 50
#define METER_CARD_H 86
#define INFO_CARD_Y  146
#define INFO_CARD_H  82

#define METER_X  48
#define PITCH    10
#define SEG_W    8
#define SEG_H    16
#define SEG_RX   2
static const int METER_Y[2] = { 66, 100 };

/* Settings-list geometry (display.c display_show_settings_list) */
#define LIST_DIV_Y      54
#define LIST_ROWS_Y     62
#define LIST_ROW_H      42
#define LIST_VISIBLE    4
#define LIST_ACCENT_X   6
#define LIST_ACCENT_W   4
#define LIST_SCROLL_X   272
#define LIST_SCROLL_W   4

/* meter scale and ballistics */
#define DB_RANGE          60.0f     /* 20 segments x 3 dB: -60..0 dBFS */
#define DECAY_PER_TICK    0.010f    /* of full scale per 10 ms tick = 60 dB/s (1 segment / 50 ms) */
#define PEAK_HOLD_MS      800
#define PEAK_DECAY_MS     40
#define READOUT_HOLD_MS   1000
#define READOUT_EVERY_MS  200

/* LED "volume" on chain A */
#define LED_CHAIN_VOL     0
#define LED_VOL_BRIGHT    40        /* of 255, scales the theme colours */

/* ======================= drawing helpers ======================= */
static int round_inset(int y, int h, int r)
{
    int dy;
    if (y < r) dy = r - 1 - y;
    else if (y >= h - r) dy = y - (h - r);
    else return 0;
    int rr = r * r - dy * dy;
    if (rr <= 0) return r;
    int root = 0;
    while ((root + 1) * (root + 1) <= rr) root++;
    return r - root;
}

static void fill_rrect(int x, int y, int w, int h, int r, uint16_t c)
{
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r <= 0) { Lcd_Rect(x, y, w, h, c); return; }
    int row = 0;
    while (row < h)
    {
        int inset = round_inset(row, h, r), start = row;
        while (row < h && round_inset(row, h, r) == inset) row++;
        Lcd_Rect(x + inset, y + start, w - 2 * inset, row - start, c);
    }
}

static void draw_card(int x, int y, int w, int h)
{
    fill_rrect(x, y, w, h, CARD_R, COL_CARD_STROKE);
    fill_rrect(x + CARD_STROKE, y + CARD_STROKE, w - 2 * CARD_STROKE, h - 2 * CARD_STROKE,
               CARD_R - CARD_STROKE, COL_BG);
}

static inline uint16_t blend565(uint16_t bg, uint16_t fg, unsigned a15)
{
    if (a15 == 0) return bg;
    if (a15 >= 15) return fg;
    int br = (bg >> 11) & 0x1F, bgg = (bg >> 5) & 0x3F, bb = bg & 0x1F;
    int fr = (fg >> 11) & 0x1F, fgg = (fg >> 5) & 0x3F, fb = fg & 0x1F;
    int r = br + ((fr - br) * (int)a15) / 15;
    int g = bgg + ((fgg - bgg) * (int)a15) / 15;
    int b = bb + ((fb - bb) * (int)a15) / 15;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static const AA4Glyph *glyph(const AA4Font *f, char c)
{
    const char *p = c ? strchr(f->chars, c) : 0;
    if (!p) p = strchr(f->chars, ' ');
    return p ? &f->glyphs[p - f->chars] : 0;
}

static int text_width(const AA4Font *f, const char *s)
{
    int w = 0;
    for (; *s; s++) { const AA4Glyph *g = glyph(f, *s); if (g) w += g->advance; }
    return w;
}

static int draw_text(const AA4Font *f, int x, int y, const char *s, uint16_t fg, uint16_t bg)
{
    static uint16_t cell[48 * 64];         /* largest glyph: fontbig (60 px) */
    for (; *s; s++)
    {
        const AA4Glyph *g = glyph(f, *s);
        if (!g) continue;
        if (g->width == 0) { Lcd_Rect(x, y, g->advance, f->height, bg); x += g->advance; continue; }
        const uint8_t *src = f->bitmap + g->offset;
        int n = g->width * f->height;
        if (n > (int)(sizeof(cell) / sizeof(cell[0]))) { x += g->advance; continue; }
        /* RLE glyph (tools/gen_font_aa4.py rle_glyph): 0x00-0x3F run of transparent, 0x40-0x7F run
         * of opaque pixels (length = low 6 bits + 1), 0x80-0xFF = low 7 bits + 1 literal alphas */
        for (int i = 0; i < n; )
        {
            uint8_t t = *src++;
            if (t & 0x80)
            {
                int c = (t & 0x7F) + 1;
                for (int k = 0; k < c && i < n; k++)
                {
                    uint8_t b = src[k >> 1];
                    cell[i++] = blend565(bg, fg, (k & 1) ? (b & 0x0F) : (b >> 4));
                }
                src += (c + 1) >> 1;
            }
            else
            {
                uint16_t px = (t & 0x40) ? fg : bg;
                for (int c = (t & 0x3F) + 1; c > 0 && i < n; c--) cell[i++] = px;
            }
        }
        Lcd_Blit(x, y, g->width, f->height, cell);
        if (g->advance > g->width) Lcd_Rect(x + g->width, y, g->advance - g->width, f->height, bg);
        x += g->advance;
    }
    return x;
}

/* ======================= state ======================= */
enum { PAGE_INPUTS, PAGE_PHONES, PAGE_RTA, PAGE_PICKER, PAGE_SETTINGS, PAGE_INPUT, PAGE_OUTLIST, PAGE_OUT,
       PAGE_SCREEN, PAGE_RTASET, PAGE_LEDS, PAGE_DESIGN, PAGE_UPDATE, PAGE_SOURCE, PAGE_NETWORK, PAGE_INLIST,
       PAGE_APPEAR, PAGE_EQLIST, PAGE_PEQ };
/* PAGE_INPUTS is the meter page, shown as "Meters"; PAGE_INLIST ("Inputs") lists Input 1/2 */
static int s_page = PAGE_INPUTS;
static int s_paused;
static uint32_t s_raw[2];
static float s_disp[2], s_peak[2];
static uint32_t s_hold_until[2], s_peak_step_at[2];
static int s_prev_lit[2], s_prev_peak[2];
static int s_dirty;                    /* settings changed, save pending */
static uint32_t s_rev;                 /* settings revision, +1 per change (web page live sync) */
static void web_redraw_tick(uint32_t now);
static uint32_t s_dirty_at, s_now;
static int s_sel, s_scroll, s_theme_before;      /* list pages */

/* Volumes in half-dB: 0 = 0 dB .. VOL_MIN = -80 dB, VOL_MUTE = mute. Line = Line 1-6 (set on the
 * Inputs page), hp = headphones (Headphones page). Applied by the PCM3168A attenuators: the
 * V3F sends "V<line><hp>" (hex attenuation codes) to the RP, which writes ATDA1-8. */
#define VOL_MIN   (-160)
#define VOL_MUTE  (-161)
#define VOL_HP_DEF (-40)
static int s_vol_line = 0, s_vol_hp = VOL_HP_DEF;
static int s_vol_sent_line = 1, s_vol_sent_hp = 1;            /* 1 = not sent yet */
/* direct monitor (Headphones page, mix mode): input share 0..100 % of the headphone crossfade */
/* direct monitor per output (Settings -> Monitor): input share 0..100 % of an equal-power
 * crossfade, and which input (0 = In 1 + In 2, 1 = In 1, 2 = In 2). Sent to the RP ('P'). */
#define MON_OUTS 12
static int s_mon_amt[MON_OUTS], s_mon_src[MON_OUTS];
static int s_net96;                              /* network-audio sample rate 96 kHz (else 48 kHz) */
/* IPv4 address (2026-12-29): automatic (DHCP, link-local fallback) or static; web page only,
 * the V5F applies it (SHM.net_st_*). Host order, mask as a netmask. */
static int s_ip_static;
static uint32_t s_ip_addr, s_ip_mask = 0xFFFFFF00u, s_ip_gw;
/* network receive stream (2026-12-29): "" automatic, "-" off, else a session name (SHM.rx_want) */
static char s_rx_want[32];
static uint32_t s_rx_seq = 1;                     /* bumped per change; SHM.rx_want_seq follows */
static uint32_t s_mon_dirty = 0xFFFu;                       /* outputs still to send to the RP */
/* output level trim (before the main volume): Line 1-6, AES 1-4, in 0.5 dB steps. The RP applies it
 * in the DAC attenuator / AES gain together with the volume (total capped at 0 dB). */
#define TRIM_OUTS 10
#define TRIM_MIN  (-80)                                       /* -40 dB */
#define TRIM_MAX  20                                          /* +10 dB */
static int s_out_trim[TRIM_OUTS];
static uint32_t s_trim_dirty = (1u << TRIM_OUTS) - 1u;       /* outputs still to send to the RP */
static int s_out;                                           /* output shown on PAGE_OUT (0..11) */
static const int s_mon_edit = 0;                            /* (Headphones mix mode removed 2026-11-15) */
static char s_rt_sent[24];                                    /* last routing/AES command sent */
static uint32_t s_vol_send_at;
#define PICKER_TIMEOUT_MS 4000
static int s_picker_from = PAGE_INPUTS;                       /* page picker: return here on timeout */
/* RTA screensaver (USB_Test vu_meter_ui_spec.md section 13): after s_ss_delay s without encoder
 * input on the Inputs/Headphones page, the RTA replaces the display; the next turn/press only
 * dismisses it. Nothing in the navigation state changes underneath. */
static int s_ss_on = 1, s_ss_delay = 10, s_rta_peak_on = 1, s_rta_src;    /* settings */
static int s_rta_fine;                         /* RTA bands: 0 = 28, 1 = 56 (setting) */
#define RTA_AGC_DEF  2000                      /* RTA auto-gain ms (V5F rta.c applies it), 0 = off */
#define RTA_HEAD_DEF 6                         /* RTA window top above the loudest band, dB */
static int s_rta_agc_ms = RTA_AGC_DEF, s_rta_head = RTA_HEAD_DEF;
static int s_ss;                                              /* screensaver showing */
static uint32_t s_last_input;

static int vol_leds(int v)                     /* chain A bar: mute = 0, -80 dB = 1 .. 0 dB = 36 */
{
    if (v <= VOL_MUTE) return 0;
    return 1 + (v - VOL_MIN) * (LED_PER_CHAIN - 1) / -VOL_MIN;
}

static uint8_t vol_att(int v) { return v <= VOL_MUTE ? 0 : (uint8_t)(255 + v); }   /* PCM3168A ATDA */

static const char *vol_text(int v, char *buf, int unit)      /* "-12.5 dB" / "0.0" / "Mute" */
{
    if (v <= VOL_MUTE) return "Mute";
    int a = -v;
    snprintf(buf, 16, "%s%d.%d%s", v < 0 ? "-" : "", a / 2, (a & 1) ? 5 : 0, unit ? " dB" : "");
    return buf;
}

/* ======================= LEDs: chain C as a volume display ======================= */
static int s_in_48v[2];
/* input settings (menu below), gains in half-dB as shown to the user.
 * Mic: one total gain = mic preamp + NJW1195 volume. The preamp (OPA1656, non-inverting, 22k/220R)
 * has 40 dB; the "pad" relay K11/K10 puts 220R across the 22k feedback resistor -> 1.99x = 6 dB.
 * The relay is no user setting any more: it is chosen from the total gain (input_apply).
 * Hi-Z: NJW volume after the unity buffer.
 * The NJW is never set below NJW_FLOOR: the stage in front of it (NJW input / preamp on +-5 V,
 * about 2.5-3 Vrms per leg) clips at about 5 Vrms differential, the ADC is full scale at 2 Vrms
 * differential -> below about -8 dB the analog stage clipped before the level meter showed it. */
#define NJW_FLOOR   (-12)                      /* -6 dB */
#define NJW_TOP     (63)                       /* +31.5 dB */
#define PRE_HI      (80)                       /* preamp 40 dB (pad off) */
#define PRE_LO      (12)                       /* preamp 6 dB (pad on, 34 dB less) */
#define MIC_MIN     (PRE_LO + NJW_FLOOR)       /* 0 dB */
#define MIC_MAX     (PRE_HI + NJW_TOP)         /* +71.5 dB */
#define PAD_ON_BELOW (PRE_HI + NJW_FLOOR)      /* pad needed below +34 dB */
#define PAD_OFF_AT  (PAD_ON_BELOW + 4)         /* pad off again from +36 dB (hysteresis: no relay chatter) */
#define HIZ_MIN     NJW_FLOOR
#define HIZ_MAX     NJW_TOP
static int clampi(int v, int lo, int hi);
static int s_in_src[2] = { 1, 1 }, s_mic_gain[2] = { PRE_HI, PRE_HI }, s_hiz_gain[2], s_in_pad[2];
static int  in_gain(int in)     { return s_in_src[in] == 2 ? s_hiz_gain[in] : s_mic_gain[in]; }
static int  in_gain_min(int in) { return s_in_src[in] == 2 ? HIZ_MIN : MIC_MIN; }
static int  in_gain_max(int in) { return s_in_src[in] == 2 ? HIZ_MAX : MIC_MAX; }
static int  in_njw(int in)      { return s_in_src[in] == 2 ? s_hiz_gain[in] : s_mic_gain[in] - (s_in_pad[in] ? PRE_LO : PRE_HI); }
static int s_out_route[8];                     /* routing (menu below) */
static uint32_t s_pol;                         /* polarity invert: bit = filter set (Line 1-6, Phones L/R, AES 1-4) */
#define FLT_SETS    12                         /* filters: Line 1-6, Phones L/R, AES 1-4 */
#define FLT_DEF_IDX 24                         /* 80 Hz */
static uint8_t s_flt[FLT_SETS][4] = {
    { FLT_DEF_IDX, 0, FLT_DEF_IDX, 0 }, { FLT_DEF_IDX, 0, FLT_DEF_IDX, 0 }, { FLT_DEF_IDX, 0, FLT_DEF_IDX, 0 },
    { FLT_DEF_IDX, 0, FLT_DEF_IDX, 0 }, { FLT_DEF_IDX, 0, FLT_DEF_IDX, 0 }, { FLT_DEF_IDX, 0, FLT_DEF_IDX, 0 },
    { FLT_DEF_IDX, 0, FLT_DEF_IDX, 0 }, { FLT_DEF_IDX, 0, FLT_DEF_IDX, 0 }, { FLT_DEF_IDX, 0, FLT_DEF_IDX, 0 },
    { FLT_DEF_IDX, 0, FLT_DEF_IDX, 0 }, { FLT_DEF_IDX, 0, FLT_DEF_IDX, 0 }, { FLT_DEF_IDX, 0, FLT_DEF_IDX, 0 } };
static uint8_t s_flt_link;                     /* bit p = pair p (Line 1/2, 3/4, 5/6, Phones) linked */
static uint8_t s_mon_link;                     /* same pairs: monitor Mix amount linked (Input stays per side) */
static int s_flip;                             /* device upside down (display 180 deg, LED rings half a turn) */
static void apply_flip(void) { Lcd_SetOrientation(s_flip ? 1 : 0); Led_SetFlip(s_flip); }
static uint32_t s_flt_dirty = (1u << FLT_SETS) - 1u;   /* sets still to send to the RP */
/* XLR connectors 1-4: 0 = Line n, 1..4 = AES n carrying USB pair 1/2, 3/4, 5/6, 7/8.
 * The SW_OUTn latching relay selects Line or AES at the connector. */
#define XLR_COUNT 4
#define AES_RELAY_LEVEL 1          /* SW_OUT FBC level for "AES" (bench-confirmed 2026-11-12 with an AES receiver) */
static int s_xlr[XLR_COUNT];

/* All three chains are rebuilt and sent together (Led_Show ~1.2 ms):
 *   chain A: L/R level of Line 1/2 (volume bar for 1 s after a volume change) (right = upper half from the top, left = lower half from the bottom),
 *   chain C: input 1 level, chain B: input 2 level - one LED per 2 dB, top LED = 0 dB,
 *            bottom = -72..-70 dB; bar with fall-back + peak-hold LED. Underneath, two dim
 *            background layers are added together: the phantom glow (whole chain, when 48 V is
 *            on) and the gain bar (gain -60..+31.5 dB over the chain length). Colour and level
 *            of each are settings (LEDs page).
 * "Bottom" is the far end of a chain (like chain A, which had to fill from there). */
#define LED_CHAIN_VU1   2
#define LED_CHAIN_VU2   1
#define LED_VU_RANGE_DB 72.0f
#define VIS_HEAD_DEF    6         /* chain A: window top above the auto-gain reference, dB */
#define VIS_RANGE_DEF   20
#define VIS_FALL_DEF    80        /* ms */
#define VIS_AGC_DEF     500       /* ms */
static int s_vis_range = VIS_RANGE_DEF, s_vis_fall_ms = VIS_FALL_DEF, s_vis_agc_ms = VIS_AGC_DEF;  /* settings */
static int s_vis_peak = 1, s_vis_weight = 1, s_vis_head = VIS_HEAD_DEF;         /* settings */
static const char *const VIS_WEIGHT_NAMES[3] = { "Full", "Mix", "Bass" };
static float s_vis_fall_k = 1.0f, s_vis_agc_up, s_vis_agc_dn;    /* one-pole factors from the ms settings */

static void vis_coeffs(void)
{
    /* envelope: one update per 20 ms block; auto gain: per 10 ms tick, falling 3x slower */
    s_vis_fall_k = s_vis_fall_ms ? 1.0f - expf(-20.0f / (float)s_vis_fall_ms) : 1.0f;
    s_vis_agc_up = s_vis_agc_ms ? 1.0f - expf(-10.0f / (float)s_vis_agc_ms) : 0.0f;
    s_vis_agc_dn = s_vis_agc_ms ? 1.0f - expf(-10.0f / (3.0f * (float)s_vis_agc_ms)) : 0.0f;
}
static int s_led_bright = 50;                  /* % (settings) */
static int s_led_speed = 1;                    /* 0 slow, 1 normal, 2 fast (settings) */
static const char *const LED_SPEED_NAMES[3] = { "Slow", "Normal", "Fast" };
static const float LED_FALL_DB[3] = { 0.6f, 1.5f, 3.0f };   /* bar, dB per 10 ms: 60 / 150 / 300 dB/s */
static const float LED_PEAK_DB[3] = { 0.2f, 0.5f, 1.0f };   /* peak LED after the hold: 20 / 50 / 100 dB/s */
static float s_vu_db[4] = { -200.0f, -200.0f, -200.0f, -200.0f }, s_vu_pk[4] = { -200.0f, -200.0f, -200.0f, -200.0f };

typedef struct { const char *name; uint8_t r, g, b; } led_color_t;
static const led_color_t LED_COLORS[] = {
    { "Red", 255, 0, 0 },     { "Orange", 255, 80, 0 }, { "Amber", 255, 150, 0 },  { "Yellow", 255, 255, 0 },
    { "Lime", 150, 255, 0 },  { "Green", 0, 255, 0 },   { "Mint", 0, 255, 120 },   { "Cyan", 0, 255, 255 },
    { "Sky", 0, 120, 255 },   { "Blue", 0, 0, 255 },    { "Violet", 140, 0, 255 }, { "Pink", 255, 0, 140 },
    { "White", 255, 255, 255 },
};
#define LED_COLOR_COUNT ((int)(sizeof(LED_COLORS) / sizeof(LED_COLORS[0])))
/* Colours are free RGB values 0xRRGGBB (web page colour picker; on the device a hue bar plus
 * White). LED_COLORS is only used to migrate settings records from before 2026-11-14. */
#define C_R(c) (((uint32_t)(c) >> 16) & 0xFFu)
#define C_G(c) (((uint32_t)(c) >> 8) & 0xFFu)
#define C_B(c) ((uint32_t)(c) & 0xFFu)
static int pal_rgb(int idx) { const led_color_t *p = &LED_COLORS[idx]; return p->r << 16 | p->g << 8 | p->b; }
#define LED_COL_DEF_48V   0xFF0000   /* Red */
#define LED_COL_DEF_GAIN  0x0000FF   /* Blue */
#define LED_LVL_DEF       3          /* % of the LED brightness (the old fixed red was ~6 %) */
static int s_ph_color = LED_COL_DEF_48V, s_ph_level = LED_LVL_DEF;     /* settings */
static int s_gain_color = LED_COL_DEF_GAIN, s_gain_level = LED_LVL_DEF;
static int s_overlap_replace;                  /* gain bar over phantom glow: 0 = mix (add), 1 = replace */
static int s_ph_pulse;                         /* phantom glow pulse: 0 off, 1 slow, 2 normal, 3 fast */
static const char *const PH_PULSE_NAMES[4] = { "Off", "Slow", "Normal", "Fast" };
static const uint16_t PH_PULSE_MS[4] = { 0, 3000, 1600, 800 };   /* one full breath */
/* VU bar colours, [0] = input chains B/C, [1] = output chain A: top colour, bottom colour (LED_COLORS
 * index), fade length and fade start in % of the bar. Below the start the bar has the bottom
 * colour, then it crossfades linearly over the fade length to the top colour (length 0 = hard
 * switch at the start). "Bottom" of chain A's halves is the outer end, "top" the middle. */
#define VU_COL_TOP 0
#define VU_COL_BOT 1
#define VU_COL_FADE 2
#define VU_COL_START 3
static const int VU_COL_DEF[4] = { 0xFF0000, 0x00FF00, 40, 50 };     /* Red, Green, 40 %, 50 % */
static int s_vu_col[3][4] = { { 0xFF0000, 0x00FF00, 40, 50 }, { 0xFF0000, 0x00FF00, 40, 50 },
                              { 0xFF0000, 0x00FF00, 40, 50 } };          /* [2] = RTA (LCD) */

/* colour of step j of n (0 = bottom) of colour set 'set' (8-bit RGB) */
static void vu_mix(int set, int j, int n, uint32_t rgb[3])
{
    const int *c = s_vu_col[set];
    float tr = (float)C_R(c[VU_COL_TOP]), tg = (float)C_G(c[VU_COL_TOP]), tb = (float)C_B(c[VU_COL_TOP]);
    float br = (float)C_R(c[VU_COL_BOT]), bg = (float)C_G(c[VU_COL_BOT]), bb = (float)C_B(c[VU_COL_BOT]);
    float t = n > 1 ? 100.0f * (float)j / (float)(n - 1) : 100.0f, m;
    if (c[VU_COL_FADE] == 0) m = t >= (float)c[VU_COL_START] ? 1.0f : 0.0f;
    else
    {
        m = (t - (float)c[VU_COL_START]) / (float)c[VU_COL_FADE];
        m = m < 0.0f ? 0.0f : m > 1.0f ? 1.0f : m;
    }
    rgb[0] = (uint32_t)(br + (tr - br) * m + 0.5f);
    rgb[1] = (uint32_t)(bg + (tg - bg) * m + 0.5f);
    rgb[2] = (uint32_t)(bb + (tb - bb) * m + 0.5f);
}
static uint32_t s_vu_pk_until[4], s_led_next;

/* LED values are 8.8 fixed point (256 = one 8-bit step); the driver dithers the fraction in
 * time (front.c), so dim colours keep their hue and fades/pulses have no visible steps. */
static uint32_t led_scale(void)                /* max channel value 0..LED_MAX_LEVEL << 8, perceptual */
{
    uint32_t b = (uint32_t)s_led_bright;
    return (((uint32_t)LED_MAX_LEVEL << 8) * b * b + 5000u) / 10000u;
}

/* never dark: a colour whose brightest channel is below one step is raised to one step (all
 * channels together, so the hue stays) - same visible floor as before the dithering */
static void led_floor(float v[3])
{
    float mx = v[0] > v[1] ? (v[0] > v[2] ? v[0] : v[2]) : (v[1] > v[2] ? v[1] : v[2]);
    if (mx > 0.0f && mx < 256.0f)
        for (int k = 0; k < 3; k++) v[k] *= 256.0f / mx;
}

static uint16_t led_u16(float v) { return v <= 0.0f ? 0 : v >= 65535.0f ? 65535 : (uint16_t)(v + 0.5f); }

/* VU colour of LED j of n (0 = bottom) for colour set 'set', scaled to the brightness */
static void led_vu_px(int chain, int from_bottom, int set, int j, int n, uint32_t sc)
{
    uint32_t c[3];
    vu_mix(set, j, n, c);
    float f = (float)sc / 255.0f, v[3] = { (float)c[0] * f, (float)c[1] * f, (float)c[2] * f };
    led_floor(v);
    Led_Set16(chain, LED_PER_CHAIN - 1 - from_bottom, led_u16(v[0]), led_u16(v[1]), led_u16(v[2]));
}

static uint16_t rgb565(int c)
{
    return (uint16_t)(((C_R(c) >> 3) << 11) | ((C_G(c) >> 2) << 5) | (C_B(c) >> 3));
}

/* hue bar: position 0..71 = hue 0..355 deg in 5 deg steps (full saturation), 72 = White */
#define HUE_POS_WHITE 72
static int hue_rgb(int deg)
{
    deg %= 360;
    int x = (deg % 60) * 255 / 60, r, g, b;
    switch (deg / 60)
    {
        case 0: r = 255; g = x; b = 0; break;
        case 1: r = 255 - x; g = 255; b = 0; break;
        case 2: r = 0; g = 255; b = x; break;
        case 3: r = 0; g = 255 - x; b = 255; break;
        case 4: r = x; g = 0; b = 255; break;
        default: r = 255; g = 0; b = 255 - x; break;
    }
    return r << 16 | g << 8 | b;
}
static int rgb_hue(int c, int *sat_full)       /* hue in degrees; *sat_full = pure hue (max 255, min 0) */
{
    int r = (int)C_R(c), g = (int)C_G(c), b = (int)C_B(c);
    int mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    if (sat_full) *sat_full = (mx == 255 && mn == 0);
    if (mx == mn) return -1;                    /* grey / white */
    int d = mx - mn, h;
    if (mx == r) h = 60 * (g - b) / d;
    else if (mx == g) h = 120 + 60 * (b - r) / d;
    else h = 240 + 60 * (r - g) / d;
    return h < 0 ? h + 360 : h;
}
static int hue_pos(int c)
{
    int h = rgb_hue(c, 0);
    if (h < 0) return HUE_POS_WHITE;
    return ((h + 2) / 5) % 72;
}
static int hue_pos_rgb(int p) { return p >= HUE_POS_WHITE ? 0xFFFFFF : hue_rgb(p * 5); }
static const char *color_text(int c, char *buf)
{
    int full, h = rgb_hue(c, &full);
    if (h < 0) return (C_R(c) == 255) ? "White" : "Grey";
    if (!full) return "Custom";
    snprintf(buf, 16, "%d", h);                /* hue in degrees; the swatch shows the colour */
    return buf;
}

static int gain_leds(int in)                   /* gain bar length, 0..LED_PER_CHAIN */
{
    int lo = in_gain_min(in), span = in_gain_max(in) - lo;
    return ((in_gain(in) - lo) * LED_PER_CHAIN + span / 2) / span;
}

/* Background of one VU chain: phantom glow + gain bar, added. Every LED of a zone (gain bar /
 * phantom only) gets exactly the same value, so the strip glows evenly even at low brightness. */
/* Phantom glow pulse: raised cosine 0..1, squared so the breath looks even to the eye (LED
 * brightness is perceived roughly as a power law), never fully off (25 % floor). led_refresh()
 * runs at 50 Hz, so the phase is taken from the clock; both inputs pulse in step. */
static float ph_pulse_factor(void)
{
    if (!s_ph_pulse) return 1.0f;
    uint32_t T = PH_PULSE_MS[s_ph_pulse];
    float s = 0.5f - 0.5f * cosf(6.2831853f * (float)(s_now % T) / (float)T);
    return 0.25f + 0.75f * s * s;              /* floor 1/4: no dither flicker (front.c LED_MIN_FRAC) */
}

static void led_background(int chain, int in, uint32_t sc)
{
    const float pr = (float)C_R(s_ph_color), pg = (float)C_G(s_ph_color), pb = (float)C_B(s_ph_color);
    const float gr = (float)C_R(s_gain_color), gg = (float)C_G(s_gain_color), gb = (float)C_B(s_gain_color);
    const float fp = s_in_48v[in] ? (float)sc * (float)s_ph_level / (100.0f * 255.0f) : 0.0f;
    const float fg = (float)sc * (float)s_gain_level / (100.0f * 255.0f);
    int gn = gain_leds(in);
    float vp[3] = { pr * fp, pg * fp, pb * fp }, vb[3] = { gr * fg, gg * fg, gb * fg }, vg[3];
    led_floor(vp);                             /* floor first, then the pulse dims it smoothly */
    led_floor(vb);
    const float pf = ph_pulse_factor();
    for (int k = 0; k < 3; k++) { vp[k] *= pf; vg[k] = (s_overlap_replace ? 0.0f : vp[k]) + vb[k]; }
    const uint16_t op[3] = { led_u16(vp[0]), led_u16(vp[1]), led_u16(vp[2]) };
    const uint16_t og[3] = { led_u16(vg[0]), led_u16(vg[1]), led_u16(vg[2]) };
    for (int j = 0; j < LED_PER_CHAIN; j++)    /* from the bottom */
    {
        const uint16_t *o = j < gn ? og : op;
        Led_Set16(chain, LED_PER_CHAIN - 1 - j, o[0], o[1], o[2]);
    }
}

/* chain A shows the volume that was just changed (Line or Headphones, encoder or web page) as a
 * bar for 1 s, then the L/R VU again. Bar = vol_leds() from the bottom, Output VU colours.
 * The LCD shows the same volume as a large centred number for that time (volpop_*, Ui_Tick). */
#define VOLBAR_MS 1000
static uint32_t s_volbar_until;
static int s_volbar_hp, s_volbar_on;
static int s_volpop, s_volpop_draw;          /* LCD overlay up / number needs drawing */
static void volbar_show(int hp)
{
    s_volbar_hp = hp; s_volbar_on = 1; s_volbar_until = s_now + VOLBAR_MS;
    s_volpop_draw = 1;
}

static void led_refresh(void)
{
    uint32_t sc = led_scale();
    Led_Fill(0, 0, 0);
    if (s_volbar_on && (int32_t)(s_now - s_volbar_until) >= 0) s_volbar_on = 0;
    if (s_volbar_on)
    {
        int lv = vol_leds(s_volbar_hp ? s_vol_hp : s_vol_line);
        for (int i = 0; i < lv && i < LED_PER_CHAIN; i++) led_vu_px(LED_CHAIN_VOL, i, 1, i, LED_PER_CHAIN, sc);
    }
    else
    /* chain A: L/R music VU of Line 1/2 (see vis_tick). Right fills the upper half from the top,
     * left the lower half from the bottom (swapped 2026-11-18); at the top of the window both meet in the middle. */
    for (int k = 0; k < 2; k++)
    {
        const int half = LED_PER_CHAIN / 2;
        const float span = (float)s_vis_range, step = span / (float)half;
        int n = (int)ceilf((s_vu_db[2 + k] + span) / step);
        if (n < 0) n = 0;
        if (n > half) n = half;
        int pj = s_vis_peak ? (int)ceilf((s_vu_pk[2 + k] + span) / step) - 1 : -1;
        for (int j = 0; j < half; j++)
        {
            if (j >= n && j != pj) continue;
            led_vu_px(LED_CHAIN_VOL, k ? LED_PER_CHAIN - 1 - j : j, 1, j, half, sc);
        }
    }
    for (int ch = 0; ch < 2; ch++)
    {
        int chain = ch ? LED_CHAIN_VU2 : LED_CHAIN_VU1;
        if (sc) led_background(chain, ch, sc);
        int n = (int)ceilf((s_vu_db[ch] + LED_VU_RANGE_DB) / 2.0f);
        if (n < 0) n = 0;
        if (n > LED_PER_CHAIN) n = LED_PER_CHAIN;
        for (int j = 0; j < n; j++) led_vu_px(chain, j, 0, j, LED_PER_CHAIN, sc);
        int pj = (int)ceilf((s_vu_pk[ch] + LED_VU_RANGE_DB) / 2.0f) - 1;
        if (pj >= n && pj < LED_PER_CHAIN) led_vu_px(chain, pj, 0, pj, LED_PER_CHAIN, sc);
    }
    Led_Show();
}

/* Chain A music VU, built like common audio visualizers rather than a peak meter (mastered
 * music has an almost constant peak level, so a peak meter barely moves):
 *   - RMS over 20 ms (V5F), max of the newest blocks, in dB;
 *   - envelope: instant attack / release time constant "VU Fallback" (ms, 0 = off);
 *   - automatic gain ("VU Autogain", rise time constant in ms, fall 3x slower, 0 = off):
 *     a reference follows the louder channel and the window
 *     ("VU Range", dB per half) is placed with its top "VU Headroom" above it; Off = fixed window,
 *     top at 0 dBFS RMS. Below -60 dBFS RMS the
 *     reference holds (pauses do not pump it up); it is limited to -36..-3 dBFS so quiet
 *     material stays low instead of being boosted to full scale. */
static float s_vis_in[2] = { -120.0f, -120.0f }, s_vis_env[2] = { -120.0f, -120.0f }, s_vis_ref = -20.0f;
static uint8_t s_vis_new[2];

void Ui_FeedRms(int ch, uint32_t mean_sq, uint32_t mean_sq_lo)
{
    if (ch < 0 || ch > 1) return;
    /* weight: full band / mix = full + bass at 4x power (+6 dB) / bass only */
    float e = s_vis_weight == 0 ? (float)mean_sq :
              s_vis_weight == 2 ? (float)mean_sq_lo : (float)mean_sq + 3.0f * (float)mean_sq_lo;
    float db = e > 0.0f ? 10.0f * log10f(e / 1073741824.0f) : -120.0f;
    if (!s_vis_new[ch] || db > s_vis_in[ch]) s_vis_in[ch] = db;   /* max until the next tick */
    s_vis_new[ch] = 1;
}

static void vis_tick(uint32_t now)                            /* every 10 ms */
{
    for (int k = 0; k < 2; k++)
    {
        if (!s_vis_new[k]) continue;                          /* no new 20 ms block this tick */
        s_vis_new[k] = 0;
        float x = s_vis_in[k], *e = &s_vis_env[k];
        *e += (x - *e) * (x > *e ? 1.0f : s_vis_fall_k);
    }
    float m = s_vis_env[0] > s_vis_env[1] ? s_vis_env[0] : s_vis_env[1];
    float top;
    if (!s_vis_agc_ms) top = 0.0f;
    else
    {
        if (m > -60.0f)
        {
            s_vis_ref += (m - s_vis_ref) * (m > s_vis_ref ? s_vis_agc_up : s_vis_agc_dn);
            if (s_vis_ref < -36.0f) s_vis_ref = -36.0f;
            if (s_vis_ref > -3.0f) s_vis_ref = -3.0f;
        }
        top = s_vis_ref + (float)s_vis_head;
    }
    for (int k = 0; k < 2; k++)                               /* bar = envelope; peak-hold LED as on B/C */
    {
        int ch = 2 + k;
        s_vu_db[ch] = s_vis_env[k] - top;
        if (s_vu_db[ch] >= s_vu_pk[ch]) { s_vu_pk[ch] = s_vu_db[ch]; s_vu_pk_until[ch] = now + 800; }
        else if ((int32_t)(now - s_vu_pk_until[ch]) >= 0)
        {
            s_vu_pk[ch] -= LED_PEAK_DB[s_led_speed];
            if (s_vu_pk[ch] < s_vu_db[ch]) s_vu_pk[ch] = s_vu_db[ch];
        }
    }
}

static void led_vu_tick(int ch, float db, uint32_t now)   /* every 10 ms */
{
    if (db > s_vu_db[ch]) s_vu_db[ch] = db;
    else { s_vu_db[ch] -= LED_FALL_DB[s_led_speed]; if (s_vu_db[ch] < -200.0f) s_vu_db[ch] = -200.0f; }
    if (s_vu_db[ch] >= s_vu_pk[ch]) { s_vu_pk[ch] = s_vu_db[ch]; s_vu_pk_until[ch] = now + 800; }
    else if ((int32_t)(now - s_vu_pk_until[ch]) >= 0)
    {
        s_vu_pk[ch] -= LED_PEAK_DB[s_led_speed];
        if (s_vu_pk[ch] < s_vu_db[ch]) s_vu_pk[ch] = s_vu_db[ch];
    }
}

/* ======================= Inputs page ======================= */
static float to_db(uint32_t peak24)
{
    if (peak24 == 0) return -200.0f;
    return 20.0f * log10f((float)peak24 / 8388607.0f);
}

static float db_to_norm(float db)
{
    float v = (db + DB_RANGE) / DB_RANGE;
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

static void draw_seg(int ch, int i, int lit)
{
    fill_rrect(METER_X + i * PITCH, METER_Y[ch], SEG_W, SEG_H, SEG_RX, lit ? LUT_LIT[i] : LUT_DIM[i]);
}

static void update_meter_row(int ch)
{
    int lit = (int)(s_disp[ch] * N_SEG + 0.5f);
    if (lit > N_SEG) lit = N_SEG;
    int peak_bar = -1;
    if (s_peak[ch] > 0.0f)
    {
        peak_bar = (int)(s_peak[ch] * N_SEG);
        if (peak_bar >= N_SEG) peak_bar = N_SEG - 1;
        if (peak_bar < lit) peak_bar = -1;
    }
    int old_lit = s_prev_lit[ch], old_peak = s_prev_peak[ch];
    int lo = old_lit < lit ? old_lit : lit, hi = old_lit > lit ? old_lit : lit;
    for (int i = lo; i < hi; i++) draw_seg(ch, i, i < lit);
    if (old_peak != peak_bar)
    {
        if (old_peak >= 0 && (old_peak < lo || old_peak >= hi)) draw_seg(ch, old_peak, old_peak < lit);
        if (peak_bar >= 0) draw_seg(ch, peak_bar, 1);
    }
    s_prev_lit[ch] = lit;
    s_prev_peak[ch] = peak_bar;
}

#define ROW_Y0   (INFO_CARD_Y + 10)
#define ROW_DY   34
#define VAL_R    (CARD_X + CARD_W - CARD_PAD)


/* "1  Mic  +6.0 dB              48V Pad" - redrawn only when a setting changes */
/* Info card row: "1  Mic  48V Pad            -23.4 dB"
 * left part (source + tags) redrawn when a setting changes, the level (RMS averaged over ~1 s,
 * 24 bit; red when the peak reached 0 dBFS in the last second; refreshed every 200 ms) only
 * when its text changes. */
#define LEVEL_X  (VAL_R - 80)                  /* level field: right-aligned in the last 80 px */
static float s_lvl_max_db[2] = { -200.0f, -200.0f };
static float s_lvl_ms[2];                      /* mean square re full scale, ~1 s exponential average */
static uint8_t s_lvl_ms_init[2];

void Ui_FeedInRms(int ch, float mean_sq)       /* every 20 ms block */
{
    if (ch < 0 || ch > 1 || !(mean_sq >= 0.0f)) return;
    if (!s_lvl_ms_init[ch]) { s_lvl_ms[ch] = mean_sq; s_lvl_ms_init[ch] = 1; }
    else s_lvl_ms[ch] += (mean_sq - s_lvl_ms[ch]) * 0.02f;       /* 20 ms / 1 s */
}
static uint32_t s_lvl_window_end, s_lvl_next;
static char s_lvl_text[2][12];

static void draw_input_info(int ch)
{
    int y = ROW_Y0 + ch * ROW_DY, x = CARD_X + CARD_PAD;
    Lcd_Rect(x, y, LEVEL_X - x, font27.height, COL_BG);
    x = draw_text(&font27, x, y, ch ? "2" : "1", COL_LABEL, COL_BG) + 12;
    x = draw_text(&font27, x, y, s_in_src[ch] == 2 ? "Hi-Z" : "Mic", COL_TITLE, COL_BG) + 10;
    if (s_in_48v[ch]) draw_text(&font27, x, y, "48V", COL_CLIP, COL_BG);
    s_lvl_text[ch][0] = 0;                     /* force the level field too */
}

static void draw_input_level(int ch)
{
    char buf[12];
    float db = s_lvl_ms[ch] > 0.0f ? 10.0f * log10f(s_lvl_ms[ch]) : -200.0f;   /* RMS, dBFS */
    if (db <= -140.0f) snprintf(buf, sizeof(buf), "---");         /* digital silence (24 bit ends at -138) */
    else if (db <= -99.95f) snprintf(buf, sizeof(buf), "%d", (int)lrintf(db));   /* -100 and below: no decimal, same width */
    else
    {
        int t = (int)lrintf(db * 10.0f), a;
        if (t > 0) t = 0;
        a = t < 0 ? -t : t;
        snprintf(buf, sizeof(buf), "%s%d.%d", t < 0 ? "-" : "", a / 10, a % 10);
    }
    int red = s_lvl_max_db[ch] > -0.5f;                            /* peak reached 0 dBFS */
    static uint8_t s_lvl_red[2];
    if (strcmp(buf, s_lvl_text[ch]) == 0 && red == s_lvl_red[ch]) return;
    strcpy(s_lvl_text[ch], buf);
    s_lvl_red[ch] = (uint8_t)red;
    int y = ROW_Y0 + ch * ROW_DY;
    int wu = text_width(&font27, " dB"), wv = text_width(&font27, buf);
    Lcd_Rect(LEVEL_X, y, VAL_R - LEVEL_X, font27.height, COL_BG);
    int xx = draw_text(&font27, VAL_R - wu - wv, y, buf, red ? COL_CLIP : COL_TITLE, COL_BG);
    draw_text(&font27, xx, y, " dB", COL_LABEL, COL_BG);
}

/* Line volume, top right of the Inputs page (title row) */
static void draw_inputs_vol(void)
{
    char b[16];
    const char *t = vol_text(s_vol_line, b, 1);
    int r = LCD_W - 8, y = TITLE_Y + 8;
    Lcd_Rect(r - 84, y, 84, font27.height, COL_BG);
    draw_text(&font27, r - text_width(&font27, t), y, t, s_vol_line <= VOL_MUTE ? COL_CLIP : COL_LABEL, COL_BG);
}

/* current sample rate, top left of the Inputs page (title row) */
static uint32_t s_rate_shown;
static void draw_inputs_rate(void)
{
    uint32_t r = (SHM.magic == IPC_MAGIC && SHM.sample_rate) ? SHM.sample_rate : 48000u;
    s_rate_shown = r;
    Lcd_Rect(8, TITLE_Y + 8, 40, font27.height, COL_BG);         /* "96k" is 35 px; title starts at 48 */
    draw_text(&font27, 8, TITLE_Y + 8, r == 96000u ? "96k" : "48k", COL_LABEL, COL_BG);   /* same colour as the volume */
}

static void draw_inputs_page(void)
{
    Lcd_Fill(COL_BG);
    /* centred in the gap between the rate (x 8..48) and the volume (from LCD_W - 92), not on
     * the screen, so a worst-case volume text never touches it */
    int w = text_width(&font38, "Meters"), gl = 48, gr = LCD_W - 92;
    int x = gl + (gr - gl - w) / 2;
    if (x < gl) x = gl;
    draw_text(&font38, x, TITLE_Y, "Meters", COL_TITLE, COL_BG);
    draw_inputs_vol();
    draw_inputs_rate();

    draw_card(CARD_X, METER_CARD_Y, CARD_W, METER_CARD_H);
    for (int ch = 0; ch < 2; ch++)
    {
        draw_text(&font38, CARD_X + CARD_PAD, METER_Y[ch] - (font38.height - SEG_H) / 2,
                  ch ? "2" : "1", COL_LABEL, COL_BG);
        for (int i = 0; i < N_SEG; i++) draw_seg(ch, i, 0);
        s_prev_lit[ch] = 0;
        s_prev_peak[ch] = -1;
    }

    draw_card(CARD_X, INFO_CARD_Y, CARD_W, INFO_CARD_H);
    for (int ch = 0; ch < 2; ch++) { draw_input_info(ch); draw_input_level(ch); }
}

/* ======================= input settings (gain / source / phantom) ======================= */
/* Input 1 = NJW1195 channel B, input 2 = channel A. Gain in 0.5 dB steps: Mic 0..+71.5 dB total
 * (preamp + NJW, pad relay automatic), Hi-Z -6..+31.5 dB (NJW). Defaults: Mic +40 dB, Hi-Z 0 dB,
 * phantom off. */
static void settings_store(void)
{
    app_settings_t a;
    a.theme = (uint8_t)s_theme;
    a.led_level = 0;                           /* unused (was the encoder LED test level) */
    a.vol_line = (uint8_t)(-s_vol_line);
    a.vol_hp = (uint8_t)(-s_vol_hp);
    a.mon_mix = 0;                             /* replaced by mon_amt / mon_src */
    for (int k = 0; k < XLR_COUNT; k++) a.xlr_mode[k] = (uint8_t)s_xlr[k];
    a.ss_on = (uint8_t)s_ss_on;
    a.ss_delay = (uint8_t)(s_ss_delay / 5);
    a.rta_peak = (uint8_t)s_rta_peak_on;
    a.rta_src = (uint8_t)s_rta_src;
    for (int i = 0; i < FLT_SETS; i++) for (int j = 0; j < 4; j++) a.flt[i][j] = s_flt[i][j];
    a.flt_link = s_flt_link;
    a.led_bright = (uint8_t)s_led_bright;
    a.led_speed = (uint8_t)s_led_speed;
    a.ph_color = (uint8_t)s_ph_color;
    a.ph_level = (uint8_t)s_ph_level;
    a.gain_color = (uint8_t)s_gain_color;
    a.gain_level = (uint8_t)s_gain_level;
    a.led_overlap = (uint8_t)s_overlap_replace;
    a.ph_pulse = (uint8_t)s_ph_pulse;
    a.mon_link = s_mon_link;
    a.flip = (uint8_t)s_flip;
    a.rta_fine = (uint8_t)s_rta_fine;
    a.rta_agc50 = (uint8_t)(s_rta_agc_ms / 50);
    a.rta_head = (uint8_t)s_rta_head;
    a.pol[0] = (uint8_t)s_pol; a.pol[1] = (uint8_t)(s_pol >> 8);
    for (int k = 0; k < TRIM_OUTS; k++) a.out_trim[k] = (uint8_t)(s_out_trim[k] + 128);
    a.vis_range = (uint8_t)s_vis_range;
    a.vis_res1 = a.vis_res2 = 0xFF;
    a.vis_fall10 = (uint8_t)(s_vis_fall_ms / 10);
    a.vis_agc50 = (uint8_t)(s_vis_agc_ms / 50);
    a.vis_peak = (uint8_t)s_vis_peak;
    a.vis_weight = (uint8_t)s_vis_weight;
    a.vis_head = (uint8_t)s_vis_head;
    for (int s = 0; s < 2; s++) for (int k = 0; k < 4; k++) a.vu_col[s][k] = (uint8_t)s_vu_col[s][k];
    for (int k = 0; k < 4; k++) a.rta_col[k] = (uint8_t)s_vu_col[2][k];
    {
        const int cs[8] = { s_ph_color, s_gain_color, s_vu_col[0][0], s_vu_col[0][1], s_vu_col[1][0],
                            s_vu_col[1][1], s_vu_col[2][0], s_vu_col[2][1] };
        a.col_ver = 1;
        for (int q = 0; q < 8; q++)
        {
            a.col_rgb[q][0] = (uint8_t)C_R(cs[q]); a.col_rgb[q][1] = (uint8_t)C_G(cs[q]); a.col_rgb[q][2] = (uint8_t)C_B(cs[q]);
        }
        a.ph_color = a.gain_color = 0xFF;                       /* palette indices no longer used */
        for (int s = 0; s < 2; s++) a.vu_col[s][0] = a.vu_col[s][1] = 0xFF;
        a.rta_col[0] = a.rta_col[1] = 0xFF;
    }
    a.mon_mask[0] = a.mon_mask[1] = 0;
    a.mon_ver = 1;
    a.net_rate = (uint8_t)s_net96;
    a.ip_ver = 1;
    a.ip_mode = (uint8_t)s_ip_static;
    a.ip_pfx = (uint8_t)__builtin_popcount(s_ip_mask);
    a.rx_ver = 1;
    memcpy(a.rx_want, s_rx_want, sizeof(a.rx_want));
    for (int b = 0; b < 4; b++) { a.ip_addr[b] = (uint8_t)(s_ip_addr >> (24 - 8 * b)); a.ip_gw[b] = (uint8_t)(s_ip_gw >> (24 - 8 * b)); }
    for (int k = 0; k < MON_OUTS; k++) { a.mon_amt[k] = (uint8_t)s_mon_amt[k]; a.mon_src[k] = (uint8_t)s_mon_src[k]; }
    for (int o = 0; o < 8; o++) a.out_route[o] = (uint8_t)s_out_route[o];
    for (int i = 0; i < 2; i++)
    {
        a.in_src[i] = (uint8_t)s_in_src[i];
        a.in_gain[i] = (int8_t)in_njw(i);         /* hardware state, as older firmware stored it */
        a.in_pad[i] = (uint8_t)s_in_pad[i];
        a.mic_gain[i] = (uint8_t)s_mic_gain[i];
        a.hiz_gain[i] = (uint8_t)(s_hiz_gain[i] + 128);
        a.in_48v[i] = (uint8_t)s_in_48v[i];
    }
    Settings_Save(&a);
}

static void mark_dirty(void) { s_dirty = 1; s_dirty_at = s_now; s_rev++; }
void Ui_BumpRev(void) { s_rev++; }               /* peq.c: EQ changed (saved there) */

static void input_set_pad(int in, int on)
{
    s_in_pad[in] = on;
    Board_RelaySet(in ? RELAY_PAD2 : RELAY_PAD1, on ? PAD_ON_LEVEL : !PAD_ON_LEVEL);   /* 25-50 ms */
}

/* Source + gain to the hardware. Mic: the pad relay follows the total gain (on below +34 dB, off
 * from +36 dB, in between it stays). A relay change is done with the NJW muted, so the gain step
 * of the preamp makes no thump; the total gain stays the same. Hi-Z leaves the relay alone. */
static void input_apply(int in)
{
    char ch = in ? 'A' : 'B';
    Njw_Select(ch, s_in_src[in]);
    if (s_in_src[in] == 1)
    {
        int g = s_mic_gain[in];
        int pad = g < PAD_ON_BELOW ? 1 : g >= PAD_OFF_AT ? 0 : s_in_pad[in];
        if (pad != s_in_pad[in])
        {
            Njw_Volume(ch, -999);                  /* mute */
            input_set_pad(in, pad);
            Delay_Ms(5);                           /* contacts settled */
        }
    }
    Njw_Volume(ch, in_njw(in));
}

static void xlr_apply(int k)
{
    Board_RelaySet(k, s_xlr[k] ? AES_RELAY_LEVEL : !AES_RELAY_LEVEL);
}

static void input_set_48v(int in, int on)
{
    s_in_48v[in] = on;
    Board_Phantom(in + 1, on);
}

/* ======================= list pages (Settings-list style) ======================= */
/* Pages:    Meters / Inputs / Headphones / RTA / Settings
 * Inputs:   Input 1 / Input 2 / < Back
 *           + Effects row: master switch of the input effects (press = on/off; settings: web page)
 * Input n:  Source / Gain / Pad / Phantom / < Back   (press = edit, turn = change, press = done)
 * Settings: Outputs / EQ / Source / Network / Display & LEDs / Update / < Back
 * Outputs:  XLR 1-4 / Line 5 / Line 6 / Phones L/R / < Back (value = "USB n" or the AES pair)
 * Output:   Mode (XLR: Line / AES) / Source (Line: USB ch, AES: USB pair) / Trim / Mix / Mix Input / HP+LP /
 *           Polarity / Link / < Back - only the rows that apply to the signal now on the connector
 * EQ:       Main EQ / Phones EQ / < Back  -> on/off + presets
 * Network:  status lines + Rate row (press = toggle 48/96 kHz, turn = back)
 * Display & LEDs: Screen / RTA / LEDs / Design / < Back
 * Design:   themes / < Back                          (turn = live preview, press = apply)
 * A long press (Ui_Back) leaves any list page, like its "< Back" row. */
enum { SET_OUTPUTS, SET_EQ, SET_SOURCE, SET_NETWORK, SET_APPEAR, SET_UPDATE, SET_BACK, SET_COUNT };
static const char *const SETTINGS_ROWS[SET_COUNT] = { "Outputs", "EQ", "Source", "Network", "Display & LEDs", "Update",
                                                      "< Back" };
enum { AP_SCREEN, AP_RTA, AP_LEDS, AP_DESIGN, AP_BACK, AP_COUNT };
/* EQ list: Main EQ / Phones EQ; each opens a page with on/off, the 4 presets (press = load), back */
enum { EQL_MAIN, EQL_HP, EQL_BACK, EQL_COUNT };
static const char *const EQLIST_ROWS[EQL_COUNT] = { "Main EQ", "Phones EQ", "< Back" };
enum { PQ_ON, PQ_P0, PQ_P3 = PQ_P0 + 3, PQ_BACK, PQ_COUNT };
static int s_peq_set;                                  /* set shown on PAGE_PEQ */
static const char *const APPEAR_ROWS[AP_COUNT] = { "Screen", "RTA", "LEDs", "Design", "< Back" };

/* Audio source (USB or AES67 network audio), see src_tick(): when a USB host and an Ethernet link
 * are both present, PAGE_SOURCE comes up as a modal picker and stays until a source is chosen.
 * With only one of them the source follows it. Published to the V5F in SHM.audio_src. */
enum { SRC_ROW_USB, SRC_ROW_NET, SRC_ROWS };
static const char *const SOURCE_ROWS[SRC_ROWS] = { "USB", "Network" };
static int s_src = AUDIO_SRC_USB;                 /* AUDIO_SRC_* (NONE while the picker is up) */
static int s_src_modal;                          /* picker opened automatically: no way out but a choice */
static int s_src_ret_page = PAGE_INPUTS, s_src_ret_sel;
/* Outputs: one list of the physical outputs - XLR 1-4, Line 5/6 (pin headers), Phones L/R - then one
 * page per output with every setting that applies. XLR n carries Line n or AES n (relay): its page
 * starts with that Mode row and shows the settings of the signal that is on the connector now.
 * Output index k (s_out) = filter set / monitor output / polarity bit: Line 1-6, Phones L/R, AES 1-4. */
#define OUTL_N 8                                     /* list rows before "< Back" */
static const char *const OUTL_NAMES[OUTL_N + 1] = { "XLR 1", "XLR 2", "XLR 3", "XLR 4", "Line 5", "Line 6",
                                                    "Phones L", "Phones R", "< Back" };
enum { OR_XLR, OR_SRC, OR_TRIM, OR_MIX, OR_MIXIN, OR_HPF, OR_HPS, OR_LPF, OR_LPS, OR_POL, OR_LINK, OR_BACK, OR_COUNT };
static const char *const OUT_ROWS[OR_COUNT] = { "Mode", "Source", "Trim", "Mix", "Mix Input", "HP Freq", "HP Slope",
                                                "LP Freq", "LP Slope", "Polarity", "Link", "< Back" };
static const char *const FLT_SLOPES[4] = { "Off", "6 dB", "12 dB", "24 dB" };
static uint8_t s_or[OR_COUNT];                      /* rows of PAGE_OUT (OR_* that apply to s_out) */
static int s_or_n;
static int out_trim_idx(int k) { return k < 6 ? k : k >= 8 ? k - 2 : -1; }   /* Line 1-6, AES 1-4; Phones: none */
static int out_xlr(int k) { return k < 4 ? k : k >= 8 ? k - 8 : -1; }        /* XLR n carries Line n or AES n */
static int outl_out(int r) { return r < 4 && s_xlr[r] ? r + 8 : r; }          /* list row -> output now on it */
static int outl_row(int k) { int x = out_xlr(k); return x >= 0 ? x : k; }    /* output -> its list row */
static void out_rows_build(void)
{
    int k = s_out;
    s_or_n = 0;
    for (int r = 0; r < OR_COUNT; r++)
    {
        if (r == OR_XLR && out_xlr(k) < 0) continue;
        if (r == OR_TRIM && out_trim_idx(k) < 0) continue;
        if (r == OR_LINK && k >= 8) continue;                      /* pairs: Line 1/2, 3/4, 5/6, Phones */
        s_or[s_or_n++] = (uint8_t)r;
    }
}
/* one Link row per pair: filter link + monitor-mix link (0 = off, 1 = only one of them, 2 = both) */
static int out_link_state(int k)
{
    int p = k / 2;
    return ((s_flt_link >> p) & 1) + ((s_mon_link >> p) & 1);
}
static const char *flt_freq_text(int idx, char *buf)
{
    /* f = 20 Hz * 2^(idx/12), integer: semitone ratio x 10000, doubled per octave (no powf:
     * the V3F has no FPU and the soft-float pow would not fit the image) */
    static const uint16_t ST[12] = { 10000, 10595, 11225, 11892, 12599, 13348, 14142, 14983, 15874, 16818,
                                     17818, 18877 };
    uint32_t f10 = ((200u * ST[idx % 12] + 5000u) / 10000u) << (idx / 12);   /* 0.1 Hz units */
    if (f10 < 9995u) snprintf(buf, 16, "%lu Hz", (unsigned long)((f10 + 5u) / 10u));
    else if (f10 < 99950u) { uint32_t c = (f10 + 50u) / 100u; snprintf(buf, 16, "%lu.%02luk", (unsigned long)(c / 100u), (unsigned long)(c % 100u)); }
    else { uint32_t c = (f10 + 500u) / 1000u; snprintf(buf, 16, "%lu.%luk", (unsigned long)(c / 10u), (unsigned long)(c % 10u)); }
    return buf;
}
/* Screen and RTA pages share the item ids; each page lists its own items */
enum { SCR_SAVER, SCR_DELAY, SCR_PEAK, SCR_SRC, SCR_BANDS, SCR_AGC, SCR_HEAD, SCR_COL, SCR_FLIP, SCR_BACK, SCR_COUNT };
static const char *const SCREEN_ROWS[SCR_COUNT] = { "Screensaver", "Delay", "Peak Hold", "Source", "Bands", "Autogain",
                                                    "Headroom", "Colors",
                                                    "Upside Down",
                                                    "< Back" };
static const uint8_t SCR_SCREEN_ITEMS[] = { SCR_SAVER, SCR_DELAY, SCR_FLIP, SCR_BACK };
static const uint8_t SCR_RTA_ITEMS[] = { SCR_SRC, SCR_BANDS, SCR_PEAK, SCR_AGC, SCR_HEAD, SCR_COL, SCR_BACK };
#define RTA_COL_ROW 5                                              /* row of SCR_COL on the RTA page */
static int scr_item(int i) { return s_page == PAGE_RTASET ? SCR_RTA_ITEMS[i] : SCR_SCREEN_ITEMS[i]; }
static int scr_rows(void) { return s_page == PAGE_RTASET ? (int)sizeof SCR_RTA_ITEMS : (int)sizeof SCR_SCREEN_ITEMS; }
static int mon_linked(int k) { return k < 8 && ((s_mon_link >> (k / 2)) & 1); }
static const char *const MON_SRC_NAMES[3] = { "In 1+2", "In 1", "In 2" };
static const char *trim_text(int v, char *buf)            /* 0.5 dB steps -> "-3.5 dB" */
{
    int a = v < 0 ? -v : v;
    snprintf(buf, 16, "%s%d.%d dB", v < 0 ? "-" : v > 0 ? "+" : "", a / 2, (a & 1) * 5);
    return buf;
}
static const char *const XLR_MODES[5] = { "Line", "AES 1/2", "AES 3/4", "AES 5/6", "AES 7/8" };
#define ROUTE_OUTS 8
static int s_out_route[ROUTE_OUTS] = { 1, 2, 3, 4, 5, 6, 7, 8 };   /* USB ch 1..8, 9..12 = mono 1+2..7+8, 0 = off */
static const char *route_text(int r, char *buf)
{
    if (r == 0) return "Off";
    if (r > 8) { int p = 2 * (r - 9) + 1; snprintf(buf, 16, "USB %d+%d", p, p + 1); return buf; }
    snprintf(buf, 16, "USB %d", r);
    return buf;
}
#define ROUTE_MAX 12
/* LEDs: a top list with sub-groups. Items have fixed ids; each group lists its item ids. */
enum { LED_BRIGHT, LED_SPEED, LED_PH_COLOR, LED_PH_LEVEL, LED_PH_PULSE, LED_GAIN_COLOR, LED_GAIN_LEVEL, LED_OVERLAP,
       LED_VIS_RANGE, LED_VIS_FALL, LED_VIS_AGC, LED_VIS_HEAD, LED_VIS_WEIGHT, LED_VIS_PEAK,
       LED_IN_TOP, LED_IN_BOT, LED_IN_FADE, LED_IN_START, LED_OUT_TOP, LED_OUT_BOT, LED_OUT_FADE, LED_OUT_START,
       LED_RTA_TOP, LED_RTA_BOT, LED_RTA_FADE, LED_RTA_START,
       LED_G_GLOW, LED_G_INCOL, LED_G_OUTVU, LED_G_OUTCOL, LED_BACK, LED_COUNT };
static const char *const LED_ROWS[LED_COUNT] = { "Brightness", "Speed", "48V", "48V Level", "48V Pulse",   /* colour rows: */
                                                 "Gain", "Gain Level", "Overlap", "Range",     /* short labels, */
                                                 "Fallback", "Autogain", "Headroom", "Weight", "Peak Hold",
                                                 "Top", "Bottom", "Fade Length", "Fade Start", /* room for the */
                                                 "Top", "Bottom", "Fade Length", "Fade Start", /* swatch + hue */
                                                 "Top", "Bottom", "Fade Length", "Fade Start",
                                                 "Input Glow", "Input Colors", "Output VU", "Output Colors",
                                                 "< Back" };
enum { LG_TOP, LG_GLOW, LG_INCOL, LG_OUTVU, LG_OUTCOL, LG_RTACOL, LG_COUNT };   /* RTA: opened from Screen */
static const uint8_t LG_TOP_ITEMS[] = { LED_BRIGHT, LED_SPEED, LED_G_GLOW, LED_G_INCOL, LED_G_OUTVU, LED_G_OUTCOL, LED_BACK };
static const uint8_t LG_GLOW_ITEMS[] = { LED_PH_COLOR, LED_PH_LEVEL, LED_PH_PULSE, LED_GAIN_COLOR, LED_GAIN_LEVEL, LED_OVERLAP, LED_BACK };
static const uint8_t LG_INCOL_ITEMS[] = { LED_IN_TOP, LED_IN_BOT, LED_IN_FADE, LED_IN_START, LED_BACK };
static const uint8_t LG_OUTVU_ITEMS[] = { LED_VIS_RANGE, LED_VIS_FALL, LED_VIS_AGC, LED_VIS_HEAD, LED_VIS_WEIGHT,
                                          LED_VIS_PEAK, LED_BACK };
static const uint8_t LG_OUTCOL_ITEMS[] = { LED_OUT_TOP, LED_OUT_BOT, LED_OUT_FADE, LED_OUT_START, LED_BACK };
static const uint8_t LG_RTACOL_ITEMS[] = { LED_RTA_TOP, LED_RTA_BOT, LED_RTA_FADE, LED_RTA_START, LED_BACK };
static const uint8_t *const LG_ITEMS[LG_COUNT] = { LG_TOP_ITEMS, LG_GLOW_ITEMS, LG_INCOL_ITEMS, LG_OUTVU_ITEMS,
                                                   LG_OUTCOL_ITEMS, LG_RTACOL_ITEMS };
static const uint8_t LG_N[LG_COUNT] = { sizeof LG_TOP_ITEMS, sizeof LG_GLOW_ITEMS, sizeof LG_INCOL_ITEMS,
                                        sizeof LG_OUTVU_ITEMS, sizeof LG_OUTCOL_ITEMS, sizeof LG_RTACOL_ITEMS };
static const char *const LG_TITLE[LG_COUNT] = { "LEDs", "Input Glow", "Input Colors", "Output VU", "Output Colors",
                                                "RTA Colors" };
static int s_led_grp;                                   /* group shown on PAGE_LEDS */
static int led_item(int row) { return LG_ITEMS[s_led_grp][row]; }
static int *led_color_ptr(int item)                     /* colour-index setting of an item, or NULL */
{
    switch (item)
    {
        case LED_PH_COLOR:   return &s_ph_color;
        case LED_GAIN_COLOR: return &s_gain_color;
        case LED_IN_TOP:     return &s_vu_col[0][VU_COL_TOP];
        case LED_IN_BOT:     return &s_vu_col[0][VU_COL_BOT];
        case LED_OUT_TOP:    return &s_vu_col[1][VU_COL_TOP];
        case LED_OUT_BOT:    return &s_vu_col[1][VU_COL_BOT];
        case LED_RTA_TOP:    return &s_vu_col[2][VU_COL_TOP];
        case LED_RTA_BOT:    return &s_vu_col[2][VU_COL_BOT];
        default:             return 0;
    }
}
static int *led_pct_ptr(int item)                       /* 0..100 % setting of an item, or NULL */
{
    switch (item)
    {
        case LED_BRIGHT:     return &s_led_bright;
        case LED_PH_LEVEL:   return &s_ph_level;
        case LED_GAIN_LEVEL: return &s_gain_level;
        case LED_IN_FADE:    return &s_vu_col[0][VU_COL_FADE];
        case LED_IN_START:   return &s_vu_col[0][VU_COL_START];
        case LED_OUT_FADE:   return &s_vu_col[1][VU_COL_FADE];
        case LED_OUT_START:  return &s_vu_col[1][VU_COL_START];
        case LED_RTA_FADE:   return &s_vu_col[2][VU_COL_FADE];
        case LED_RTA_START:  return &s_vu_col[2][VU_COL_START];
        default:             return 0;
    }
}
enum { IN_SOURCE, IN_GAIN, IN_PHANTOM, IN_BACK, IN_COUNT };
static const char *const INPUT_ROWS[IN_COUNT] = { "Source", "Gain", "Phantom", "< Back" };
#define DESIGN_ROWS (THEME_COUNT + 1)          /* themes + "< Back" */
enum { INL_IN1, INL_IN2, INL_FX, INL_BACK, INL_COUNT };
static const char *const INLIST_ROWS[INL_COUNT] = { "Input 1", "Input 2", "Effects", "< Back" };
enum { PICK_REC, PICK_INLIST, PICK_PHONES, PICK_RTA, PICK_SETTINGS, PICK_COUNT };
static const char *const PICK_ROWS[PICK_COUNT] = { "Meters", "Inputs", "Headphones", "RTA", "Settings" };
static const int PICK_PAGE[PICK_COUNT] = { PAGE_INPUTS, PAGE_INLIST, PAGE_PHONES, PAGE_RTA, PAGE_SETTINGS };

static int s_input;                            /* input shown on PAGE_INPUT (0/1) */
static int s_editing;

static int list_count(void)
{
    return s_page == PAGE_PICKER ? PICK_COUNT : s_page == PAGE_SETTINGS ? SET_COUNT : s_page == PAGE_INPUT ? IN_COUNT :
           s_page == PAGE_INLIST ? INL_COUNT : s_page == PAGE_APPEAR ? AP_COUNT : s_page == PAGE_PEQ ? PQ_COUNT :
           s_page == PAGE_SOURCE ? SRC_ROWS : s_page == PAGE_EQLIST ? EQL_COUNT :
           s_page == PAGE_OUTLIST ? OUTL_N + 1 : s_page == PAGE_OUT ? s_or_n :
           s_page == PAGE_SCREEN || s_page == PAGE_RTASET ? scr_rows() :
           s_page == PAGE_LEDS ? LG_N[s_led_grp] : DESIGN_ROWS;
}

static const char *list_row(int i)
{
    if (s_page == PAGE_PICKER) return PICK_ROWS[i];
    if (s_page == PAGE_SOURCE) return SOURCE_ROWS[i];
    if (s_page == PAGE_OUT) return OUT_ROWS[s_or[i]];
    if (s_page == PAGE_OUTLIST) return OUTL_NAMES[i];
    if (s_page == PAGE_EQLIST) return EQLIST_ROWS[i];
    if (s_page == PAGE_SETTINGS) return SETTINGS_ROWS[i];
    if (s_page == PAGE_INPUT) return INPUT_ROWS[i];
    if (s_page == PAGE_INLIST) return INLIST_ROWS[i];
    if (s_page == PAGE_APPEAR) return APPEAR_ROWS[i];
    if (s_page == PAGE_PEQ)
    {
        if (i == PQ_ON) return "EQ";
        if (i == PQ_BACK) return "< Back";
        static char nm[PQ_COUNT][24];                  /* preset name, shortened to fit the row */
        const char *n = Peq_PresetName(s_peq_set, i - PQ_P0);
        if (!n) return "Empty";
        int maxw = LCD_W - 16 - MARGIN_X - 12 - (Peq_Active(s_peq_set) == i - PQ_P0 ? text_width(&font38, "Active") : 0);
        int k = 0;
        for (; n[k] && k < 23; k++) nm[i][k] = n[k];
        nm[i][k] = 0;
        while (k > 1 && text_width(&font38, nm[i]) > maxw) { nm[i][--k] = 0; nm[i][k - 1] = '.'; }
        return nm[i];
    }
    if (s_page == PAGE_LEDS) return LED_ROWS[led_item(i)];
    if (s_page == PAGE_SCREEN || s_page == PAGE_RTASET) return SCREEN_ROWS[scr_item(i)];
    return i < THEME_COUNT ? THEME_NAMES[i] : "< Back";
}

static const char *list_value(int i, char *buf)
{
    if (s_page == PAGE_LEDS)
    {
        int item = led_item(i);
        int *cp = led_color_ptr(item), *pp = led_pct_ptr(item);
        if (cp) return color_text(*cp, buf);
        if (pp) { snprintf(buf, 16, "%d %%", *pp); return buf; }
        switch (item)
        {
            case LED_SPEED:      return LED_SPEED_NAMES[s_led_speed];
            case LED_PH_PULSE:   return PH_PULSE_NAMES[s_ph_pulse];
            case LED_G_GLOW: case LED_G_INCOL: case LED_G_OUTVU: case LED_G_OUTCOL: return ">";
            case LED_OVERLAP:    return s_overlap_replace ? "Replace" : "Mix";
            case LED_VIS_RANGE:  snprintf(buf, 16, "%d dB", s_vis_range); return buf;
            case LED_VIS_FALL:   if (!s_vis_fall_ms) return "Off";
                                 snprintf(buf, 16, "%d ms", s_vis_fall_ms); return buf;
            case LED_VIS_AGC:    if (!s_vis_agc_ms) return "Off";
                                 snprintf(buf, 16, "%d ms", s_vis_agc_ms); return buf;
            case LED_VIS_PEAK:   return s_vis_peak ? "On" : "Off";
            case LED_VIS_HEAD:   snprintf(buf, 16, "%d dB", s_vis_head); return buf;
            case LED_VIS_WEIGHT: return VIS_WEIGHT_NAMES[s_vis_weight];
            default:             return "";
        }
    }
    if (s_page == PAGE_SOURCE) return (i == SRC_ROW_NET ? AUDIO_SRC_AES67 : AUDIO_SRC_USB) == s_src ? "Active" : "";
    if (s_page == PAGE_SETTINGS)
    {
        if (i == SET_SOURCE) return s_src == AUDIO_SRC_AES67 ? "Network" : s_src == AUDIO_SRC_USB ? "USB" : "?";
        if (i == SET_OUTPUTS || i == SET_EQ || i == SET_NETWORK || i == SET_APPEAR) return ">";
        return "";
    }
    if (s_page == PAGE_APPEAR) return i < AP_BACK ? ">" : "";
    if (s_page == PAGE_INLIST) return i == INL_FX ? (Fx_On() ? "On" : "Off") : "";
    if (s_page == PAGE_EQLIST) return i < EQL_BACK ? (Peq_On(i) ? "On" : "Off") : "";
    if (s_page == PAGE_PEQ)
    {
        if (i == PQ_ON) return Peq_On(s_peq_set) ? "On" : "Off";
        if (i >= PQ_P0 && i <= PQ_P3 && Peq_Active(s_peq_set) == i - PQ_P0) return "Active";
        return "";
    }
    if (s_page == PAGE_OUTLIST)              /* value: "USB 3" (line signal) or "AES 1/2" (XLR in AES mode) */
    {
        if (i >= OUTL_N) return "";
        int k = outl_out(i);
        return k >= 8 ? XLR_MODES[s_xlr[k - 8]] : route_text(s_out_route[k], buf);
    }
    if (s_page == PAGE_OUT)
    {
        int k = s_out;
        const uint8_t *f = s_flt[k];
        switch (s_or[i])
        {
            case OR_XLR:   return s_xlr[out_xlr(k)] ? "AES" : "Line";
            case OR_SRC:   if (k < 8) return route_text(s_out_route[k], buf);
                           snprintf(buf, 16, "USB %s", XLR_MODES[s_xlr[k - 8]] + 4); return buf;   /* "USB 1/2" */
            case OR_TRIM:  return trim_text(s_out_trim[out_trim_idx(k)], buf);
            case OR_MIX:   if (!s_mon_amt[k]) return "Off";
                           snprintf(buf, 16, "%d %%", s_mon_amt[k]); return buf;
            case OR_MIXIN: return MON_SRC_NAMES[s_mon_src[k]];
            case OR_HPF:   return flt_freq_text(f[0], buf);
            case OR_HPS:   return FLT_SLOPES[f[1] & 3];
            case OR_LPF:   return flt_freq_text(f[2], buf);
            case OR_LPS:   return FLT_SLOPES[f[3] & 3];
            case OR_POL:   return (s_pol >> k) & 1u ? "Invert" : "Normal";
            case OR_LINK:  { int l = out_link_state(k); return l == 2 ? "On" : l ? "Part" : "Off"; }
            default:       return "";
        }
    }
    if (s_page == PAGE_SCREEN || s_page == PAGE_RTASET)
        switch (scr_item(i))
        {
            case SCR_SAVER: return s_ss_on ? "On" : "Off";
            case SCR_DELAY: snprintf(buf, 16, "%d s", s_ss_delay); return buf;
            case SCR_PEAK:  return s_rta_peak_on ? "On" : "Off";
            case SCR_SRC:   return s_rta_src ? "Inputs" : "USB 1/2";
            case SCR_BANDS: return s_rta_fine ? "56" : "28";
            case SCR_AGC:   if (!s_rta_agc_ms) return "Off";
                            snprintf(buf, 16, "%d ms", s_rta_agc_ms); return buf;
            case SCR_HEAD:  snprintf(buf, 16, "%d dB", s_rta_head); return buf;
            case SCR_COL:   return ">";
            case SCR_FLIP:  return s_flip ? "On" : "Off";
            default:        return "";
        }
    if (s_page != PAGE_INPUT) return "";
    switch (i)
    {
        case IN_SOURCE: return s_in_src[s_input] == 2 ? "Hi-Z" : "Mic";
        case IN_GAIN:
        {
            int g = in_gain(s_input), a = g < 0 ? -g : g;
            snprintf(buf, 16, "%s%d.%d dB", g < 0 ? "-" : g > 0 ? "+" : "", a / 2, (a & 1) ? 5 : 0);
            return buf;
        }
        case IN_PHANTOM: return s_in_48v[s_input] ? "48V" : "Off";
        default: return "";
    }
}

/* Hue bar in the title area while a colour row is edited: hue 0..355 deg, White block at the
 * right end, marker = current colour. The title comes back when editing ends (full redraw). */
#define HUEBAR_X  MARGIN_X
#define HUEBAR_W  216                        /* 72 hue positions x 3 px */
#define HUEBAR_WW 22                         /* White block */
#define HUEBAR_Y  (TITLE_Y + 8)
#define HUEBAR_H  24
static void draw_hue_bar(int c)
{
    Lcd_Rect(0, TITLE_Y - 4, LCD_W, LIST_DIV_Y - TITLE_Y + 2, COL_BG);
    for (int p = 0; p < 72; p++) Lcd_Rect(HUEBAR_X + 3 * p, HUEBAR_Y, 3, HUEBAR_H, rgb565(hue_rgb(p * 5)));
    Lcd_Rect(HUEBAR_X + HUEBAR_W + 4, HUEBAR_Y, HUEBAR_WW, HUEBAR_H, 0xFFFF);
    int p = hue_pos(c);
    int x = p >= HUE_POS_WHITE ? HUEBAR_X + HUEBAR_W + 4 + HUEBAR_WW / 2 : HUEBAR_X + 3 * p + 1;
    Lcd_Rect(x - 3, HUEBAR_Y - 5, 7, 4, COL_TITLE);         /* marker above and below */
    Lcd_Rect(x - 3, HUEBAR_Y + HUEBAR_H + 1, 7, 4, COL_TITLE);
    Lcd_Rect(x - 1, HUEBAR_Y, 2, HUEBAR_H, 0x0000);
}

/* Signature of everything a list row shows (index, texts, colours, swatch), so a web change
 * repaints only the rows that actually look different (web_redraw_tick). */
static uint32_t s_row_sig[LIST_VISIBLE];
static uint32_t sig_mix(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }
static uint32_t sig_str(uint32_t h, const char *t) { while (*t) h = sig_mix(h, (uint8_t)*t++); return sig_mix(h, 0); }
static uint32_t list_row_sig(int i)
{
    char vbuf[16];
    uint32_t h = sig_mix(2166136261u, (uint32_t)i);
    h = sig_mix(h, (uint32_t)s_page);
    h = sig_mix(h, (uint32_t)((i == s_sel) | (s_editing << 1)));
    h = sig_str(h, list_row(i));
    h = sig_str(h, list_value(i, vbuf));
    h = sig_mix(h, COL_DIM); h = sig_mix(h, COL_TITLE); h = sig_mix(h, COL_ACTIVE);
    if (s_page == PAGE_INPUT && i == IN_PHANTOM) h = sig_mix(h, (uint32_t)s_in_48v[s_input]);
    int *cp = s_page == PAGE_LEDS ? led_color_ptr(led_item(i)) : 0;
    if (cp) h = sig_mix(h, (uint32_t)*cp);
    if (s_page == PAGE_DESIGN) h = sig_mix(h, (uint32_t)s_theme_before);
    return h;
}

/* One list row (clear = repaint its band first). Changing a value or moving the selection
 * redraws only the affected rows - not the whole screen. */
static void draw_list_row(int i, int clear)
{
    char vbuf[16];
    int slot = i - s_scroll;
    if (slot < 0 || slot >= LIST_VISIBLE || i >= list_count()) return;
    s_row_sig[slot] = list_row_sig(i);
    {
        int y = LIST_ROWS_Y + slot * LIST_ROW_H;
        if (clear) Lcd_Rect(0, y - 3, LIST_SCROLL_X - 2, font38.height + 6, COL_BG);
        int selected = (i == s_sel);
        uint16_t fg = !selected ? COL_DIM : (s_editing ? COL_ACTIVE : COL_TITLE);
        if (selected) Lcd_Rect(LIST_ACCENT_X, y, LIST_ACCENT_W, font38.height, fg);
        if (selected && s_editing)                                   /* focus frame */
        {
            Lcd_Rect(2, y - 3, LCD_W - 12, 1, COL_ACTIVE);
            Lcd_Rect(2, y + font38.height + 2, LCD_W - 12, 1, COL_ACTIVE);
            Lcd_Rect(2, y - 3, 1, font38.height + 6, COL_ACTIVE);
            Lcd_Rect(LCD_W - 11, y - 3, 1, font38.height + 6, COL_ACTIVE);
        }
        draw_text(&font38, MARGIN_X, y, list_row(i), fg, COL_BG);
        const char *v = list_value(i, vbuf);
        if (v[0])
        {
            uint16_t vc = fg;
            if (s_page == PAGE_INPUT && i == IN_PHANTOM && s_in_48v[s_input]) vc = COL_CLIP;   /* 48 V in red */
            int vx = LCD_W - 16 - text_width(&font38, v);
            draw_text(&font38, vx, y, v, vc, COL_BG);
            int *cp = s_page == PAGE_LEDS ? led_color_ptr(led_item(i)) : 0;
            if (cp) fill_rrect(vx - 22, y + 11, 14, 16, 3, rgb565(*cp));               /* colour swatch */
            if (cp && selected && s_editing) draw_hue_bar(*cp);
        }
        if (s_page == PAGE_DESIGN && i == s_theme_before && i < THEME_COUNT)     /* saved theme: swatch */
        {
            int x = MARGIN_X + text_width(&font38, THEME_NAMES[i]) + 12;
            for (int k = 0; k < 5; k++)
                fill_rrect(x + k * 10, y + 11, 8, 16, 2, THEMES[i].lut_lit[k * 4 + 2]);
        }
    }
}

static void draw_list_page(void)
{
    int count = list_count();
    if (s_sel < s_scroll) s_scroll = s_sel;
    if (s_sel >= s_scroll + LIST_VISIBLE) s_scroll = s_sel - LIST_VISIBLE + 1;
    if (s_scroll > count - LIST_VISIBLE) s_scroll = count - LIST_VISIBLE;
    if (s_scroll < 0) s_scroll = 0;

    Lcd_Fill(COL_BG);
    const char *title = s_page == PAGE_SOURCE ? "Audio Source" : s_page == PAGE_PICKER ? "Pages" : s_page == PAGE_SETTINGS ? "Settings" : s_page == PAGE_INLIST ? "Inputs" : s_page == PAGE_APPEAR ? "Display & LEDs" :
                        s_page == PAGE_PEQ ? (s_peq_set ? "Phones EQ" : "Main EQ") : s_page == PAGE_INPUT ? (s_input ? "Input 2" : "Input 1") : s_page == PAGE_LEDS ? LG_TITLE[s_led_grp] :
                        s_page == PAGE_OUTLIST ? "Outputs" : s_page == PAGE_OUT ? OUTL_NAMES[outl_row(s_out)] : s_page == PAGE_EQLIST ? "EQ" :
                        s_page == PAGE_SCREEN ? "Screen" : s_page == PAGE_RTASET ? "RTA" : "Design";
    draw_text(&font38, MARGIN_X, TITLE_Y, title, COL_TITLE, COL_BG);
    Lcd_Rect(MARGIN_X, LIST_DIV_Y, LCD_W - 2 * MARGIN_X, 1, COL_DIVIDER);

    if (count > LIST_VISIBLE)
    {
        int track_h = LIST_VISIBLE * LIST_ROW_H - 4;
        Lcd_Rect(LIST_SCROLL_X, LIST_ROWS_Y, LIST_SCROLL_W, track_h, COL_TRACK);
        int thumb_h = track_h * LIST_VISIBLE / count;
        int thumb_y = LIST_ROWS_Y + track_h * s_scroll / count;
        Lcd_Rect(LIST_SCROLL_X, thumb_y, LIST_SCROLL_W, thumb_h, COL_LABEL);
    }

    for (int slot = 0; slot < LIST_VISIBLE && s_scroll + slot < count; slot++)
        draw_list_row(s_scroll + slot, 0);
    if (s_page == PAGE_SOURCE)                                   /* explanation below the two rows */
    {
        static const char *const l[2] = { "USB and network are", "both connected: choose" };
        static const char *const m[2] = { "Turn: choose", "Press: use this source" };
        const char *const *t = s_src_modal ? l : m;
        for (int k = 0; k < 2; k++)
            draw_text(&font27, MARGIN_X, LIST_ROWS_Y + 2 * LIST_ROW_H + 6 + k * 32, t[k], COL_LABEL, COL_BG);
    }
}

/* ======================= Network status page ======================= */
/* Full draw on entry; after that net_lines_update() (every 1 s, and on a web rate change) redraws
 * only the status lines whose text or colour changed - a full repaint stalled the loop each second. */
static uint32_t s_net_drawn_at;
#define NET_LINE_H 27
#define NET_LINES  5
static char s_net_txt[NET_LINES][32];
static uint16_t s_net_col[NET_LINES];
static int s_net_rate_shown = -1;

static void net_line(int k, const char *t, uint16_t c)
{
    if (c == s_net_col[k] && strcmp(t, s_net_txt[k]) == 0) return;
    strncpy(s_net_txt[k], t, sizeof(s_net_txt[k]) - 1);
    s_net_txt[k][sizeof(s_net_txt[k]) - 1] = 0;
    s_net_col[k] = c;
    int y = LIST_DIV_Y + 4 + k * NET_LINE_H;
    Lcd_Rect(MARGIN_X, y, LCD_W - MARGIN_X, font27.height, COL_BG);
    draw_text(&font27, MARGIN_X, y, s_net_txt[k], c, COL_BG);
}

static void net_rate_row(void)
{
    if (s_net_rate_shown == s_net96) return;
    s_net_rate_shown = s_net96;
    int y = LCD_H - font38.height - 4;
    const char *r = s_net96 ? "96 kHz" : "48 kHz";
    int w = text_width(&font38, "96 kHz") + 8;
    Lcd_Rect(LCD_W - 16 - w, y, w, font38.height, COL_BG);
    draw_text(&font38, LCD_W - 16 - text_width(&font38, r), y, r, COL_TITLE, COL_BG);
}

static void net_lines_update(void)
{
    char b[48];
    uint32_t f = SHM.net_flags, ip = SHM.net_ip;
    if (!(f & NETF_LINK)) snprintf(b, sizeof(b), "No link");
    else snprintf(b, sizeof(b), "Link %lu Mbit/s", (unsigned long)((f >> 8) & 0xFF));
    net_line(0, b, COL_TITLE);
    if (ip)
    {
        static const char *const how[4] = { "", " (DHCP)", " (link-local)", " (static)" };
        int n = snprintf(b, sizeof(b), "%lu.%lu.%lu.%lu", (unsigned long)(ip >> 24), (unsigned long)(ip >> 16 & 255),
                         (unsigned long)(ip >> 8 & 255), (unsigned long)(ip & 255));
        snprintf(b + n, sizeof(b) - n, "%s", how[SHM.net_ip_mode & 3]);
        if (text_width(&font27, b) > LCD_W - 2 * MARGIN_X && SHM.net_ip_mode == 2) snprintf(b + n, sizeof(b) - n, " (LL)");
        if (text_width(&font27, b) > LCD_W - 2 * MARGIN_X) b[n] = 0;
    }
    else snprintf(b, sizeof(b), "No address");
    net_line(1, b, COL_TITLE);
    if (f & NETF_PTP_MASTER) snprintf(b, sizeof(b), "PTP master");
    else if (f & NETF_PTP_SLAVE)
    {
        int32_t o = SHM.ptp_offset_ns, a = o < 0 ? -o : o;
        snprintf(b, sizeof(b), "PTP slave %s%ld us", (f & NETF_PTP_LOCKED) ? "" : "(no lock) ", (long)(a / 1000));
    }
    else snprintf(b, sizeof(b), "PTP -");
    net_line(2, b, COL_TITLE);
    snprintf(b, sizeof(b), "Out: %s", (f & NETF_TX_ON) ? (const char *)SHM.tx_name : "-");
    b[30] = 0;
    net_line(3, b, COL_LABEL);
    snprintf(b, sizeof(b), "In: %s", SHM.rx_name[0] ? (const char *)SHM.rx_name : "-");
    b[30] = 0;
    net_line(4, b, (f & NETF_RX_ACTIVE) ? COL_LABEL : COL_DIM);
    net_rate_row();
    s_net_drawn_at = s_now;
}

static void draw_network_page(void)
{
    Lcd_Fill(COL_BG);
    draw_text(&font38, MARGIN_X, TITLE_Y, "Network", COL_TITLE, COL_BG);
    Lcd_Rect(MARGIN_X, LIST_DIV_Y, LCD_W - 2 * MARGIN_X, 1, COL_DIVIDER);
    for (int k = 0; k < NET_LINES; k++) s_net_txt[k][0] = 0;   /* force (lines are never empty) */
    /* Rate: the one setting here, drawn as a selected list row (press = toggle, turn = back) */
    int y = LCD_H - font38.height - 4;
    Lcd_Rect(LIST_ACCENT_X, y, LIST_ACCENT_W, font38.height, COL_TITLE);
    draw_text(&font38, MARGIN_X, y, "Rate", COL_TITLE, COL_BG);
    s_net_rate_shown = -1;
    net_lines_update();
}

/* ======================= RTA (page + screensaver) ======================= */
/* USB_Test vu_meter_ui_spec.md section 11: no chrome, 28 bars x 20 segments or (setting "Bands")
 * 56 bars x 40 segments over the whole panel (280 / 28 = 10 px pitch, 280 / 56 = 5 px; 240 / 20 =
 * 12 px per segment, 240 / 40 = 6 px), theme LUT colours, half-height peak caps. Levels come from
 * the V5F (SHM.rta_lv/pk, 0..255 = 60 dB). */
#define RTA_MAXB      56
static int rta_nb(void) { return s_rta_fine ? 56 : 28; }
#define RTA_PITCH     (280 / rta_nb())
#define RTA_BAR_W     (RTA_PITCH - 1)
#define RTA_MAXSEG    40
#define RTA_NSEG      (s_rta_fine ? 40 : 20)
#define RTA_SEG_PITCH (240 / RTA_NSEG)
#define RTA_SEG_H     (RTA_SEG_PITCH - 1)
#define RTA_PEAK_H    (s_rta_fine ? 2 : RTA_SEG_H / 2)
#define RTA_TOP_R     2                         /* corner radius of each bar's top segment */
#define RTA_BG        0x0000u                     /* plain black, independent of the theme */
enum { RTA_OFF, RTA_BODY, RTA_TOP };              /* segment states */
static int s_rta_lit[RTA_MAXB], s_rta_pk[RTA_MAXB];
static uint32_t s_rta_seq;
static uint16_t s_rta_lut[RTA_MAXSEG];            /* from the "RTA Colors" setting */

static void rta_build_lut(void)
{
    const int ns = RTA_NSEG;
    for (int i = 0; i < ns; i++)
    {
        uint32_t c[3];
        vu_mix(2, i, ns, c);
        s_rta_lut[i] = (uint16_t)(((c[0] >> 3) << 11) | ((c[1] >> 2) << 5) | (c[2] >> 3));
    }
}

static int rta_state(int i, int lit)
{
    return i >= lit ? RTA_OFF : i == lit - 1 ? RTA_TOP : RTA_BODY;
}

/* OFF = black, BODY = plain segment, TOP = segment with rounded top corners. The TOP variant
 * paints its corner insets black itself, so it can be drawn straight over a BODY segment. */
static void rta_seg(int b, int i, int st)
{
    int x = b * RTA_PITCH, y = LCD_H - (i + 1) * RTA_SEG_PITCH + 1;
    if (st == RTA_OFF) { Lcd_Rect(x, y, RTA_BAR_W, RTA_SEG_H, RTA_BG); return; }
    uint16_t c = s_rta_lut[i];
    int row = 0;
    if (st == RTA_TOP && !s_rta_fine)                   /* 56 bands: 4 px bars, square tops look better */
        for (; row < RTA_TOP_R; row++)
        {
            int in = round_inset(row, 2 * RTA_TOP_R, RTA_TOP_R);
            if (in)
            {
                Lcd_Rect(x, y + row, in, 1, RTA_BG);
                Lcd_Rect(x + RTA_BAR_W - in, y + row, in, 1, RTA_BG);
            }
            Lcd_Rect(x + in, y + row, RTA_BAR_W - 2 * in, 1, c);
        }
    Lcd_Rect(x, y + row, RTA_BAR_W, RTA_SEG_H - row, c);
}

static void rta_peak_seg(int b, int i)
{
    int y = LCD_H - (i + 1) * RTA_SEG_PITCH + 1 + (RTA_SEG_H - RTA_PEAK_H) / 2;
    fill_rrect(b * RTA_PITCH, y, RTA_BAR_W, RTA_PEAK_H, 1, s_rta_lut[i]);
}

static void rta_draw_full(void)
{
    rta_build_lut();
    Lcd_Fill(RTA_BG);
    for (int b = 0; b < RTA_MAXB; b++)
    {
        s_rta_lit[b] = 0;
        s_rta_pk[b] = -1;
    }
    s_rta_seq = SHM.rta_seq - 1u;                  /* force the first update */
}

static void rta_update(void)
{
    if (SHM.magic != IPC_MAGIC || SHM.rta_seq == s_rta_seq) return;
    s_rta_seq = SHM.rta_seq;
    const int nb = rta_nb(), ns = RTA_NSEG;
    if ((int)SHM.rta_nb_done != nb) return;            /* V5F still on the other band count */
    for (int b = 0; b < nb; b++)
    {
        int lit = (SHM.rta_lv[b] * ns + 127) / 255;
        int pk = -1;
        if (s_rta_peak_on && SHM.rta_pk[b])
        {
            pk = SHM.rta_pk[b] * ns / 255;
            if (pk >= ns) pk = ns - 1;
            if (pk < lit) pk = -1;
        }
        int old = s_rta_lit[b], opk = s_rta_pk[b];
        int lo = old < lit ? old : lit, hi = old > lit ? old : lit;
        for (int i = lo; i < hi; i++) rta_seg(b, i, rta_state(i, lit));
        if (lit > old && old > 0) rta_seg(b, old - 1, RTA_BODY);    /* old top is now body */
        if (lit < old && lit > 0) rta_seg(b, lit - 1, RTA_TOP);     /* body is now the top */
        if (opk != pk)
        {
            if (opk >= 0 && (opk < lo || opk >= hi)) rta_seg(b, opk, rta_state(opk, lit));
            if (pk >= 0) rta_peak_seg(b, pk);
        }
        s_rta_lit[b] = lit;
        s_rta_pk[b] = pk;
    }
}

/* ======================= Headphones page ======================= */
/* Card: the headphone volume (big number + dB). The monitor mix is set per output in
 * Settings -> Monitor (the mix mode of this page was removed 2026-11-15). */
#define PH_CARD_H  86
#define PH_NUM_Y   (METER_CARD_Y + 12)
#define PH_MIX_Y   (METER_CARD_Y + 90)
#define PH_BAR_Y   (METER_CARD_Y + 126)
#define PH_BAR_X0  (CARD_X + CARD_PAD + 10)
#define PH_BAR_X1  (CARD_X + CARD_W - CARD_PAD - 10)
#define PH_IN_X0   (CARD_X + CARD_STROKE + 2)
#define PH_IN_W    (CARD_W - 2 * CARD_STROKE - 4)

static void draw_phones_value(void)
{
    char b[16];
    Lcd_Rect(PH_IN_X0, PH_NUM_Y, PH_IN_W, fontbig.height, COL_BG);
    if (s_vol_hp <= VOL_MUTE)
    {
        draw_text(&font38, (LCD_W - text_width(&font38, "Mute")) / 2,
                  PH_NUM_Y + (fontbig.height - font38.height) / 2, "Mute", s_mon_edit ? COL_DIM : COL_CLIP, COL_BG);
        return;
    }
    const char *t = vol_text(s_vol_hp, b, 0);
    int wn = text_width(&fontbig, t), wu = text_width(&font27, " dB");
    int x = draw_text(&fontbig, (LCD_W - wn - wu) / 2, PH_NUM_Y, t, s_mon_edit ? COL_DIM : COL_TITLE, COL_BG);
    draw_text(&font27, x, PH_NUM_Y + 25, " dB", COL_LABEL, COL_BG);   /* ~same baseline as the digits */
}

static __attribute__((unused)) void draw_phones_mix(void)
{
    char b[16];
    uint16_t fg = s_mon_edit ? COL_ACTIVE : COL_LABEL;
    Lcd_Rect(PH_IN_X0, PH_MIX_Y, PH_IN_W, PH_BAR_Y + 24 - PH_MIX_Y, COL_BG);
    draw_text(&font27, CARD_X + CARD_PAD, PH_MIX_Y, "USB", fg, COL_BG);
    draw_text(&font27, CARD_X + CARD_W - CARD_PAD - text_width(&font27, "Input"), PH_MIX_Y, "Input", fg, COL_BG);
    snprintf(b, sizeof(b), "-");
    draw_text(&font27, (LCD_W - text_width(&font27, b)) / 2, PH_MIX_Y, b, s_mon_edit ? COL_ACTIVE : COL_TITLE, COL_BG);
    Lcd_Rect(PH_BAR_X0, PH_BAR_Y + 10, PH_BAR_X1 - PH_BAR_X0, 4, COL_TRACK);
    int kx = PH_BAR_X0;
    fill_rrect(kx - 5, PH_BAR_Y, 10, 24, 3, s_mon_edit ? COL_ACTIVE : COL_LABEL);
}

static void draw_phones_page(void)
{
    Lcd_Fill(COL_BG);
    int w = text_width(&font38, "Headphones");
    draw_text(&font38, (LCD_W - w) / 2, TITLE_Y, "Headphones", COL_TITLE, COL_BG);
    draw_card(CARD_X, METER_CARD_Y, CARD_W, PH_CARD_H);
    draw_phones_value();
}

static void draw_update_page(void)
{
    Lcd_Fill(COL_BG);
    int w = text_width(&font38, "Update");
    draw_text(&font38, (LCD_W - w) / 2, TITLE_Y, "Update", COL_TITLE, COL_BG);
    draw_card(CARD_X, METER_CARD_Y, CARD_W, 120);
    static const char *const l[3] = { "Press: restart into", "USB update mode", "Turn: cancel" };
    for (int k = 0; k < 3; k++)
        draw_text(&font27, (LCD_W - text_width(&font27, l[k])) / 2, METER_CARD_Y + 14 + k * 33, l[k],
                  k == 2 ? COL_LABEL : COL_TITLE, COL_BG);
}

static void set_theme(int idx)
{
    if (idx < 0 || idx >= THEME_COUNT) idx = 0;
    s_theme = idx;
    T = &THEMES[idx];
}

/* volume overlay: only the changed volume, large and centred, while the LED volume bar is up */
static void volpop_draw(void)
{
    if (!s_volpop) { Lcd_Fill(COL_BG); s_volpop = 1; }
    int v = s_volbar_hp ? s_vol_hp : s_vol_line, y = (LCD_H - fontbig.height) / 2;
    Lcd_Rect(0, y, LCD_W, fontbig.height, COL_BG);
    if (v <= VOL_MUTE)
    {
        draw_text(&font38, (LCD_W - text_width(&font38, "Mute")) / 2, y + (fontbig.height - font38.height) / 2,
                  "Mute", COL_CLIP, COL_BG);
        return;
    }
    char b[16];
    const char *t = vol_text(v, b, 0);
    int wn = text_width(&fontbig, t), wu = text_width(&font27, " dB");
    int x = draw_text(&fontbig, (LCD_W - wn - wu) / 2, y, t, COL_TITLE, COL_BG);
    draw_text(&font27, x, y + 25, " dB", COL_LABEL, COL_BG);
}

/* ======================= public ======================= */
static void redraw(void);
static void volpop_end(void)
{
    s_volpop = 0;
    if (s_paused) return;
    if (s_ss) rta_draw_full();
    else redraw();
}

static void redraw(void)
{
    s_volpop = 0;
    if (s_page == PAGE_RTA) rta_draw_full();
    else if (s_page == PAGE_UPDATE) draw_update_page();
    else if (s_page == PAGE_NETWORK) draw_network_page();
    else if (s_page == PAGE_PHONES) draw_phones_page();
    else if (s_page == PAGE_INPUTS) draw_inputs_page();
    else draw_list_page();                                       /* all other pages are lists */
}

static void go(int page, int sel)
{
    if (page == PAGE_OUT) out_rows_build();
    s_page = page;
    s_sel = sel;
    s_scroll = 0;
    s_editing = 0;
    redraw();
}

void Ui_Init(void)
{
    Lcd_SetOrientation(0);
    s_paused = 0;
    s_page = PAGE_INPUTS;
    app_settings_t a;
    int loaded = (Settings_Load(&a) == 0);
    Fx_Init();                                                   /* input effects (own flash record) */
    Peq_Init();                                                  /* parametric EQ (own flash record) */
    if (loaded)
    {
        set_theme(a.theme);
        s_vol_line = a.vol_line <= -VOL_MUTE ? -(int)a.vol_line : 0;            /* 0xFF = older record */
        s_vol_hp = a.vol_hp <= -VOL_MUTE ? -(int)a.vol_hp : VOL_HP_DEF;
        for (int k = 0; k < XLR_COUNT; k++) s_xlr[k] = a.xlr_mode[k] <= 4 ? a.xlr_mode[k] : 0;
        s_ss_on = a.ss_on <= 1 ? a.ss_on : 1;                                     /* 0xFF = older record */
        s_ss_delay = (a.ss_delay >= 1 && a.ss_delay <= 60) ? a.ss_delay * 5 : 10;
        s_rta_peak_on = a.rta_peak <= 1 ? a.rta_peak : 1;
        s_rta_src = a.rta_src == 1;
        for (int i = 0; i < FLT_SETS; i++)                                      /* 0xFF = older record */
        {
            s_flt[i][0] = a.flt[i][0] <= 120 ? a.flt[i][0] : FLT_DEF_IDX;
            s_flt[i][1] = a.flt[i][1] <= 3 ? a.flt[i][1] : 0;
            s_flt[i][2] = a.flt[i][2] <= 120 ? a.flt[i][2] : FLT_DEF_IDX;
            s_flt[i][3] = a.flt[i][3] <= 3 ? a.flt[i][3] : 0;
        }
        s_flt_link = a.flt_link <= 0x0F ? a.flt_link : 0;
        s_led_bright = a.led_bright <= 100 ? a.led_bright : 50;          /* 0xFF in older records */
        s_led_speed = a.led_speed <= 2 ? a.led_speed : 1;
        s_ph_color = a.ph_color < LED_COLOR_COUNT ? pal_rgb(a.ph_color) : LED_COL_DEF_48V;   /* 0xFF = older */
        s_ph_level = a.ph_level <= 100 ? a.ph_level : LED_LVL_DEF;
        s_gain_color = a.gain_color < LED_COLOR_COUNT ? pal_rgb(a.gain_color) : LED_COL_DEF_GAIN;
        s_gain_level = a.gain_level <= 100 ? a.gain_level : LED_LVL_DEF;
        s_overlap_replace = a.led_overlap == 1;                                    /* 0xFF = older: mix */
        s_ph_pulse = a.ph_pulse <= 3 ? a.ph_pulse : 0;                             /* 0xFF = older: off */
        s_mon_link = a.mon_link <= 0x0F ? a.mon_link : 0;                          /* 0xFF = older: none */
        s_flip = a.flip == 1;                                                      /* 0xFF = older: normal */
        s_rta_fine = a.rta_fine == 1;                                              /* 0xFF = older: 28 bands */
        s_rta_agc_ms = a.rta_agc50 <= 100 ? a.rta_agc50 * 50 : RTA_AGC_DEF;
        s_rta_head = a.rta_head <= 24 ? a.rta_head : RTA_HEAD_DEF;
        s_pol = a.pol[1] <= 0x0F ? (uint32_t)a.pol[0] | (uint32_t)a.pol[1] << 8 : 0;   /* 0xFF = older: none */
        for (int k = 0; k < TRIM_OUTS; k++)                                        /* 0xFF = older: 0 dB */
            s_out_trim[k] = (a.out_trim[k] >= 128 + TRIM_MIN && a.out_trim[k] <= 128 + TRIM_MAX) ? a.out_trim[k] - 128 : 0;
        s_vis_range = (a.vis_range >= 10 && a.vis_range <= 40) ? a.vis_range : VIS_RANGE_DEF;
        s_vis_fall_ms = a.vis_fall10 <= 100 ? a.vis_fall10 * 10 : VIS_FALL_DEF;
        s_vis_agc_ms = a.vis_agc50 <= 100 ? a.vis_agc50 * 50 : VIS_AGC_DEF;
        s_vis_peak = a.vis_peak != 0;                                              /* 0xFF = older: on */
        s_vis_weight = a.vis_weight <= 2 ? a.vis_weight : 1;
        s_vis_head = a.vis_head <= 12 ? a.vis_head : VIS_HEAD_DEF;
        for (int s = 0; s < 2; s++)                                             /* 0xFF = older record */
            for (int k = 0; k < 4; k++)
            {
                int v = a.vu_col[s][k], ok = k < 2 ? v < LED_COLOR_COUNT : v <= 100;
                s_vu_col[s][k] = ok ? (k < 2 ? pal_rgb(v) : v) : VU_COL_DEF[k];
            }
        for (int k = 0; k < 4; k++)
        {
            int v = a.rta_col[k], ok = k < 2 ? v < LED_COLOR_COUNT : v <= 100;
            s_vu_col[2][k] = ok ? (k < 2 ? pal_rgb(v) : v) : VU_COL_DEF[k];
        }
        if (a.col_ver == 1)                                                      /* free RGB colours */
        {
            int *cs[8] = { &s_ph_color, &s_gain_color, &s_vu_col[0][0], &s_vu_col[0][1], &s_vu_col[1][0],
                           &s_vu_col[1][1], &s_vu_col[2][0], &s_vu_col[2][1] };
            for (int q = 0; q < 8; q++) *cs[q] = a.col_rgb[q][0] << 16 | a.col_rgb[q][1] << 8 | a.col_rgb[q][2];
        }
        s_net96 = a.net_rate == 1;                                               /* 0xFF older -> 48 kHz */
        if (a.rx_ver == 1)                                                       /* 0xFF older -> automatic */
        {
            memcpy(s_rx_want, a.rx_want, sizeof(s_rx_want));
            s_rx_want[sizeof(s_rx_want) - 1] = 0;
        }
        if (a.ip_ver == 1 && a.ip_pfx >= 8 && a.ip_pfx <= 30)                    /* 0xFF older -> automatic */
        {
            s_ip_static = a.ip_mode == 1;
            s_ip_mask = 0xFFFFFFFFu << (32 - a.ip_pfx);
            s_ip_addr = s_ip_gw = 0;
            for (int b = 0; b < 4; b++) { s_ip_addr = s_ip_addr << 8 | a.ip_addr[b]; s_ip_gw = s_ip_gw << 8 | a.ip_gw[b]; }
        }
        if (a.mon_ver == 1)                                                      /* per-output monitor mix */
            for (int k = 0; k < MON_OUTS; k++)
            {
                s_mon_amt[k] = a.mon_amt[k] <= 100 ? a.mon_amt[k] : 0;
                s_mon_src[k] = a.mon_src[k] <= 2 ? a.mon_src[k] : 0;
            }
        else                                         /* older record: one amount for the ticked outputs */
        {
            uint32_t mm = (uint32_t)a.mon_mask[0] | (uint32_t)a.mon_mask[1] << 8;
            int amt = a.mon_mix <= 100 ? a.mon_mix : 0;
            if (mm > 0xFFFu) mm = 0xC0u;                                         /* 0xFFFF = even older: Phones */
            for (int k = 0; k < MON_OUTS; k++) { s_mon_amt[k] = ((mm >> k) & 1u) ? amt : 0; s_mon_src[k] = 0; }
        }
        for (int o = 0; o < ROUTE_OUTS; o++)                                       /* 0xFF = older: 1:1 */
            s_out_route[o] = a.out_route[o] <= ROUTE_MAX ? a.out_route[o] : o + 1;
        for (int i = 0; i < 2; i++)
        {
            s_in_src[i] = (a.in_src[i] == 2) ? 2 : 1;
            int njw = (a.in_gain[i] >= -120 && a.in_gain[i] <= NJW_TOP) ? a.in_gain[i] : 0;
            int h = (int)a.hiz_gain[i] - 128;
            s_in_pad[i] = a.in_pad[i] == 1;
            if (a.mic_gain[i] >= MIC_MIN && a.mic_gain[i] <= MIC_MAX) s_mic_gain[i] = a.mic_gain[i];
            else s_mic_gain[i] = s_in_src[i] == 1                    /* older: NJW + pad -> the same total */
                ? clampi(njw + (s_in_pad[i] ? PRE_LO : PRE_HI), MIC_MIN, MIC_MAX) : PRE_HI;
            if (a.hiz_gain[i] != 0xFF && h >= HIZ_MIN && h <= HIZ_MAX) s_hiz_gain[i] = h;
            else s_hiz_gain[i] = s_in_src[i] == 2 ? clampi(njw, HIZ_MIN, HIZ_MAX) : 0;
        }
    }
    vis_coeffs();
    for (int in = 0; in < 2; in++)                 /* defined state: the pad relays are latching */
    {
        input_set_pad(in, s_in_pad[in]);           /* as saved; input_apply switches it if the gain needs */
        input_apply(in);
        input_set_48v(in, loaded && a.in_48v[in] == 1);   /* phantom restored as saved */
    }
    for (int k = 0; k < XLR_COUNT; k++) xlr_apply(k);   /* defined state: the SW_OUT relays are latching */
    apply_flip();                                        /* upside-down mounting (saved setting) */
    redraw();
    led_refresh();
}

void Ui_FeedPeak(int ch, uint32_t peak24)
{
    if (ch < 0 || ch > 1) return;
    if (peak24 > s_raw[ch]) s_raw[ch] = peak24;
}

void Ui_Pause(int on)
{
    if (on) { s_paused = 1; return; }
    if (s_paused) { apply_flip(); s_paused = 0; redraw(); }
}

int Ui_Paused(void) { return s_paused; }
int Ui_LedLevel(void) { return vol_leds(s_page == PAGE_PHONES ? s_vol_hp : s_vol_line); }

/* filter sets -> RP: "Q" + set(1) + hp idx(2) + hp slope(1) + lp idx(2) + lp slope(1) hex.
 * One changed set per UI tick; every 100 ms one set is re-sent round-robin (RP restart). */
/* direct monitor to the RP: 'P' + output + share (2 hex) + input, one changed output per UI tick,
 * all of them again every 1.2 s (round robin, so a restarted RP gets them) */
static void mon_publish(uint32_t now)
{
    static uint32_t next_refresh;
    static int rr;
    if (SHM.magic != IPC_MAGIC || SHM.tdm_state != TDM_RUNNING) { s_mon_dirty = (1u << MON_OUTS) - 1u; return; }
    if ((int32_t)(now - next_refresh) >= 0) { next_refresh = now + 100; s_mon_dirty |= 1u << rr; rr = (rr + 1) % MON_OUTS; }
    if (!s_mon_dirty) return;
    int k = 0;
    while (!((s_mon_dirty >> k) & 1u)) k++;
    s_mon_dirty &= ~(1u << k);
    char b[8];
    snprintf(b, sizeof(b), "P%X%02X%X", k, s_mon_amt[k], s_mon_src[k]);
    for (int i = 0; b[i]; i++) RPLink_PutChar((uint8_t)b[i]);
}

/* output level trims to the RP: 'U' + output (0-5 Line, 6-9 AES) + 0.5 dB steps + 0x80 (2 hex),
 * one changed output per UI tick, all again round robin (100 ms each) for a restarted RP */
static void trim_publish(uint32_t now)
{
    static uint32_t next_refresh;
    static int rr;
    if (SHM.magic != IPC_MAGIC || SHM.tdm_state != TDM_RUNNING) { s_trim_dirty = (1u << TRIM_OUTS) - 1u; return; }
    if ((int32_t)(now - next_refresh) >= 0) { next_refresh = now + 100; s_trim_dirty |= 1u << rr; rr = (rr + 1) % TRIM_OUTS; }
    if (!s_trim_dirty) return;
    int k = 0;
    while (!((s_trim_dirty >> k) & 1u)) k++;
    s_trim_dirty &= ~(1u << k);
    char b[8];
    snprintf(b, sizeof(b), "U%X%02X", k, (unsigned)(s_out_trim[k] + 0x80) & 0xFFu);
    for (int i = 0; b[i]; i++) RPLink_PutChar((uint8_t)b[i]);
}

static void flt_publish(uint32_t now)
{
    static uint32_t next_refresh;
    static int rr;
    if (SHM.magic != IPC_MAGIC || SHM.tdm_state != TDM_RUNNING) { s_flt_dirty = (1u << FLT_SETS) - 1u; return; }
    if ((int32_t)(now - next_refresh) >= 0) { next_refresh = now + 100; s_flt_dirty |= 1u << rr; rr = (rr + 1) % FLT_SETS; }
    if (!s_flt_dirty) return;
    int set = 0;
    while (!((s_flt_dirty >> set) & 1u)) set++;
    s_flt_dirty &= ~(1u << set);
    char b[12];
    snprintf(b, sizeof(b), "Q%X%02X%X%02X%X", set, s_flt[set][0], s_flt[set][1], s_flt[set][2], s_flt[set][3]);
    for (int i = 0; b[i]; i++) RPLink_PutChar((uint8_t)b[i]);
}

/* console: set a filter like the menu does (saved, sent to the RP) */
void Ui_SetFilter(int set, int hp_idx, int hp_slope, int lp_idx, int lp_slope)
{
    if (set < 0 || set >= FLT_SETS) return;
    s_flt[set][0] = (uint8_t)(hp_idx > 120 ? 120 : hp_idx); s_flt[set][1] = (uint8_t)(hp_slope & 3);
    s_flt[set][2] = (uint8_t)(lp_idx > 120 ? 120 : lp_idx); s_flt[set][3] = (uint8_t)(lp_slope & 3);
    s_flt_dirty |= 1u << set;
    mark_dirty();
}

static int vol_step(int v, int steps, uint32_t dt)
{
    int mult = dt < 25u ? 8 : dt < 40u ? 4 : dt < 90u ? 2 : 1;      /* fast turn = bigger steps */
    v += steps * mult;
    if (v < VOL_MUTE) v = VOL_MUTE;                                  /* below -80 dB = mute */
    if (v > 0) v = 0;
    return v;
}

/* send the volumes to the RP (only while the TDM link runs: the V5F uses the same UART for
 * its S/G handshake). On change at most every 20 ms, otherwise repeated every second so a
 * restarted RP gets them too (the RP only writes the DAC when a value changes). */
static void vol_publish(uint32_t now)
{
    if (SHM.magic != IPC_MAGIC || SHM.tdm_state != TDM_RUNNING) { s_vol_sent_line = 1; return; }
    char r[24];
    snprintf(r, sizeof(r), "R%X%X%X%X%X%X%X%XA%X%X%X%XI%03lX", s_out_route[0], s_out_route[1], s_out_route[2],
             s_out_route[3], s_out_route[4], s_out_route[5], s_out_route[6], s_out_route[7],
             s_xlr[0], s_xlr[1], s_xlr[2], s_xlr[3], (unsigned long)(s_pol & 0xFFFu));
    int changed = (s_vol_line != s_vol_sent_line || s_vol_hp != s_vol_sent_hp ||
                   strcmp(r, s_rt_sent) != 0);
    int32_t since = (int32_t)(now - s_vol_send_at);
    if (changed ? since < 20 : since < 1000) return;
    s_vol_send_at = now;
    s_vol_sent_line = s_vol_line;
    s_vol_sent_hp = s_vol_hp;
    strcpy(s_rt_sent, r);
    char b[40];
    snprintf(b, sizeof(b), "V%02X%02X%s", vol_att(s_vol_line), vol_att(s_vol_hp), r);
    for (int i = 0; b[i]; i++) RPLink_PutChar((uint8_t)b[i]);
}

static void input_edit(int steps, uint32_t dt)
{
    int in = s_input;
    switch (s_sel)
    {
        case IN_SOURCE:
            s_in_src[in] = (s_in_src[in] == 1) ? 2 : 1;
            input_apply(in);
            if (s_page == PAGE_INPUT) draw_list_row(IN_GAIN, 1);   /* each source has its own gain */
            break;
        case IN_GAIN:
        {
            int mult = dt < 25u ? 8 : dt < 40u ? 4 : dt < 90u ? 2 : 1;   /* fast turn = bigger steps */
            int g = clampi(in_gain(in) + steps * mult, in_gain_min(in), in_gain_max(in));
            if (s_in_src[in] == 2) s_hiz_gain[in] = g; else s_mic_gain[in] = g;
            input_apply(in);
            break;
        }
        case IN_PHANTOM: input_set_48v(in, !s_in_48v[in]); break;
    }
    mark_dirty();
    if (s_page == PAGE_INPUT) draw_list_row(s_sel, 1);
}

/* Output page: turn while a row is edited. Linked pairs (Line 1/2, 3/4, 5/6, Phones): the partner
 * follows the filters and the Mix amount, as with the web page. */
static void out_flt_follow(int k)
{
    if (k < 8 && ((s_flt_link >> (k / 2)) & 1))
    {
        for (int j = 0; j < 4; j++) s_flt[k ^ 1][j] = s_flt[k][j];
        s_flt_dirty |= 1u << (k ^ 1);
    }
}
static void out_mix_follow(int k)
{
    if (mon_linked(k)) { s_mon_amt[k ^ 1] = s_mon_amt[k]; s_mon_dirty |= 1u << (k ^ 1); }
}
static void out_edit(int steps, uint32_t dt)
{
    int k = s_out, dir = steps > 0 ? 1 : -1;
    uint8_t *f = s_flt[k];
    switch (s_or[s_sel])
    {
        case OR_XLR:                                                 /* Mode: any turn = Line <-> AES */
        {
            int x = out_xlr(k), r = s_out_route[x];
            /* AES starts on the USB pair of the Line source (USB 3 or USB 3+4 mono -> 3/4; Off -> 1/2) */
            s_xlr[x] = s_xlr[x] ? 0 : r >= 9 ? r - 8 : r >= 1 ? (r + 1) / 2 : 1;
            xlr_apply(x);
            s_out = s_xlr[x] ? x + 8 : x;                            /* the page shows the other signal now */
            out_rows_build();                                        /* Mode stays row 0, still being edited */
            mark_dirty();
            draw_list_page();
            return;
        }
        case OR_SRC:
            if (k >= 8)                                              /* AES: USB pair 1/2 .. 7/8 */
            {
                int x = k - 8, v = s_xlr[x] + dir;
                s_xlr[x] = v < 1 ? 1 : v > 4 ? 4 : v;
            }
            else                                                     /* Off, USB 1..8, USB 1+2 .. 7+8 */
            {
                int v = s_out_route[k] + dir;
                s_out_route[k] = v < 0 ? 0 : v > ROUTE_MAX ? ROUTE_MAX : v;
            }
            break;
        case OR_TRIM:                                                /* fast turn = bigger steps */
        {
            int t = out_trim_idx(k), v = s_out_trim[t] + steps * (dt < 40u ? 4 : dt < 90u ? 2 : 1);
            s_out_trim[t] = v < TRIM_MIN ? TRIM_MIN : v > TRIM_MAX ? TRIM_MAX : v;
            s_trim_dirty |= 1u << t;
            break;
        }
        case OR_MIX:
        {
            int m = s_mon_amt[k] + steps * (dt < 40u ? 5 : dt < 90u ? 2 : 1);
            s_mon_amt[k] = m < 0 ? 0 : m > 100 ? 100 : m;
            s_mon_dirty |= 1u << k;
            out_mix_follow(k);
            break;
        }
        case OR_MIXIN:                                               /* per side, not linked */
        {
            int v = s_mon_src[k] + dir;
            s_mon_src[k] = v < 0 ? 0 : v > 2 ? 2 : v;
            s_mon_dirty |= 1u << k;
            break;
        }
        case OR_HPF: case OR_LPF:                                    /* fast = 1/3 octave */
        {
            int j = s_or[s_sel] == OR_HPF ? 0 : 2, v = f[j] + steps * (dt < 60u ? 4 : 1);
            f[j] = (uint8_t)(v < 0 ? 0 : v > 120 ? 120 : v);
            s_flt_dirty |= 1u << k;
            out_flt_follow(k);
            break;
        }
        case OR_HPS: case OR_LPS:
        {
            int j = s_or[s_sel] == OR_HPS ? 1 : 3, v = f[j] + dir;
            f[j] = (uint8_t)(v < 0 ? 0 : v > 3 ? 3 : v);
            s_flt_dirty |= 1u << k;
            out_flt_follow(k);
            break;
        }
        case OR_POL:                                                 /* per output, not linked */
            s_pol ^= 1u << k;
            break;
        case OR_LINK:                                                /* off / partly -> both on; on -> both off */
        {
            uint8_t bit = (uint8_t)(1u << (k / 2));
            if (out_link_state(k) == 2) { s_flt_link &= (uint8_t)~bit; s_mon_link &= (uint8_t)~bit; }
            else
            {
                s_flt_link |= bit; s_mon_link |= bit;
                out_flt_follow(k);                                   /* the partner copies this output */
                out_mix_follow(k);
            }
            break;
        }
        default:
            return;
    }
    mark_dirty();
    draw_list_row(s_sel, 1);
}

void Ui_Encoder(int steps, uint32_t dt)
{
    if (s_paused || steps == 0) return;
    s_last_input = s_now;
    if (s_ss)                                                    /* RTA screensaver up */
    {
        s_ss = 0;
        if (s_page == PAGE_INPUTS) { }                           /* volume overlay replaces it right away */
        else if (s_page == PAGE_PHONES) redraw();                /* page back, then the volume step */
        else { redraw(); return; }                               /* elsewhere input only dismisses it */
    }
    if (s_volpop && s_page != PAGE_INPUTS && s_page != PAGE_RTA) volpop_end();   /* other pages: page back first */
    switch (s_page)
    {
        case PAGE_RTA:                                               /* turn = Line volume (overlay, then RTA back) */
        case PAGE_INPUTS:                                            /* turn = Line volume */
        {
            int v = vol_step(s_vol_line, steps, dt);
            if (v != s_vol_line) { s_vol_line = v; mark_dirty(); }
            volbar_show(0);                                          /* also at the limit: shows where it is */
            volpop_draw();                                           /* LCD overlay now, not on the next tick */
            s_volpop_draw = 0;
            led_refresh();
            break;
        }
        case PAGE_PHONES:                                            /* turn = headphone volume */
        {
            int v = vol_step(s_vol_hp, steps, dt);
            if (v != s_vol_hp) { s_vol_hp = v; draw_phones_value(); volbar_show(1); led_refresh(); mark_dirty(); }
            break;
        }
        case PAGE_UPDATE:
            go(PAGE_SETTINGS, SET_UPDATE);                           /* turn = cancel */
            break;
        case PAGE_NETWORK:
            go(PAGE_SETTINGS, SET_NETWORK);
            break;
        default:
        {
            if (s_editing && (s_page == PAGE_SCREEN || s_page == PAGE_RTASET))
            {
                int dir = steps > 0 ? 1 : -1, it = scr_item(s_sel);
                if (it == SCR_SAVER) s_ss_on = !s_ss_on;
                else if (it == SCR_PEAK) s_rta_peak_on = !s_rta_peak_on;
                else if (it == SCR_SRC) s_rta_src = !s_rta_src;
                else if (it == SCR_BANDS) s_rta_fine = !s_rta_fine;
                else if (it == SCR_AGC)
                {
                    int v = s_rta_agc_ms + dir * (dt < 60u ? 250 : 50);
                    s_rta_agc_ms = v < 0 ? 0 : v > 5000 ? 5000 : v;
                }
                else if (it == SCR_HEAD)
                {
                    int v = s_rta_head + dir;
                    s_rta_head = v < 0 ? 0 : v > 24 ? 24 : v;
                }
                else if (it == SCR_FLIP)                          /* whole screen turns: full redraw */
                {
                    s_flip = !s_flip;
                    apply_flip();
                    mark_dirty();
                    draw_list_page();
                    led_refresh();
                    break;
                }
                else if (it == SCR_DELAY)
                {
                    int v = s_ss_delay + dir * (dt < 60u ? 15 : 5);
                    s_ss_delay = v < 5 ? 5 : v > 300 ? 300 : v;
                }
                mark_dirty();
                draw_list_row(s_sel, 1);
                break;
            }
            if (s_editing && s_page == PAGE_OUT) { out_edit(steps, dt); break; }
            if (s_editing && s_page == PAGE_LEDS)
            {
                int dir = steps > 0 ? 1 : -1;
                int item = led_item(s_sel);
                int *cp = led_color_ptr(item);
                if (cp) item = -1;                                       /* colour rows */
                if (cp)                                                  /* hue bar: 5 deg, 15 when fast */
                {
                    int p = hue_pos(*cp) + dir * (dt < 60u ? 3 : 1);
                    *cp = hue_pos_rgb(p < 0 ? 0 : p > HUE_POS_WHITE ? HUE_POS_WHITE : p);
                }
                switch (item)
                {
                    case -1: break;
                    case LED_SPEED:
                    {
                        int v = s_led_speed + dir;
                        s_led_speed = v < 0 ? 0 : v > 2 ? 2 : v;
                        break;
                    }
                    case LED_OVERLAP:
                        s_overlap_replace = !s_overlap_replace;
                        break;
                    case LED_PH_PULSE:
                    {
                        int v = s_ph_pulse + dir;
                        s_ph_pulse = v < 0 ? 0 : v > 3 ? 3 : v;
                        break;
                    }
                    case LED_VIS_RANGE:
                    {
                        int v = s_vis_range + 2 * dir;
                        s_vis_range = v < 10 ? 10 : v > 40 ? 40 : v;
                        break;
                    }
                    case LED_VIS_FALL:                                   /* 10 ms steps, 50 when turned fast */
                    {
                        int v = s_vis_fall_ms + dir * (dt < 60u ? 50 : 10);
                        s_vis_fall_ms = v < 0 ? 0 : v > 1000 ? 1000 : v;
                        vis_coeffs();
                        break;
                    }
                    case LED_VIS_AGC:                                    /* 50 ms steps, 250 when turned fast */
                    {
                        int v = s_vis_agc_ms + dir * (dt < 60u ? 250 : 50);
                        s_vis_agc_ms = v < 0 ? 0 : v > 5000 ? 5000 : v;
                        vis_coeffs();
                        break;
                    }
                    case LED_VIS_PEAK:
                        s_vis_peak = !s_vis_peak;
                        break;
                    case LED_VIS_HEAD:
                    {
                        int v = s_vis_head + dir;
                        s_vis_head = v < 0 ? 0 : v > 12 ? 12 : v;
                        break;
                    }
                    case LED_VIS_WEIGHT:
                    {
                        int v = s_vis_weight + dir;
                        s_vis_weight = v < 0 ? 0 : v > 2 ? 2 : v;
                        break;
                    }
                    default:                                             /* the % rows */
                    {
                        int *p = led_pct_ptr(item);
                        if (!p) break;
                        int mult = item == LED_BRIGHT ? (dt < 60u ? 10 : 5)
                                                      : (dt < 40u ? 5 : dt < 90u ? 2 : 1);   /* 1 % per slow click */
                        int v = *p + steps * mult;
                        *p = v < 0 ? 0 : v > 100 ? 100 : v;
                        break;
                    }
                }
                mark_dirty();
                led_refresh();
                draw_list_row(s_sel, 1);
                break;
            }
            if (s_editing) { input_edit(steps, dt); break; }
            int v = s_sel + steps, n = list_count();
            if (v < 0) v = 0;
            if (v > n - 1) v = n - 1;
            if (v == s_sel) return;
            int old = s_sel, old_scroll = s_scroll;
            s_sel = v;
            if (s_page == PAGE_DESIGN)
            {
                set_theme(s_sel < THEME_COUNT ? s_sel : s_theme_before);   /* live preview */
                led_refresh();                                         /* LED colours follow the theme */
                draw_list_page();                                          /* all colours change */
                break;
            }
            if (s_sel < s_scroll) s_scroll = s_sel;
            if (s_sel >= s_scroll + LIST_VISIBLE) s_scroll = s_sel - LIST_VISIBLE + 1;
            if (s_scroll != old_scroll) draw_list_page();                  /* list scrolled */
            else { draw_list_row(old, 1); draw_list_row(s_sel, 1); }
            break;
        }
    }
}

void Ui_Button(void)
{
    if (s_paused) return;
    s_last_input = s_now;
    if (s_ss) { s_ss = 0; redraw(); return; }
    if (s_volpop) volpop_end();                                  /* page back before acting on it */
    switch (s_page)
    {
        case PAGE_INPUTS:                                            /* press = page picker */
            s_picker_from = PAGE_INPUTS;
            go(PAGE_PICKER, PICK_REC);
            break;
        case PAGE_RTA:
            s_picker_from = PAGE_RTA;
            go(PAGE_PICKER, PICK_RTA);
            break;
        case PAGE_SCREEN:
        case PAGE_RTASET:
            if (scr_item(s_sel) == SCR_BACK) go(PAGE_APPEAR, s_page == PAGE_RTASET ? AP_RTA : AP_SCREEN);
            else if (scr_item(s_sel) == SCR_COL) { s_led_grp = LG_RTACOL; go(PAGE_LEDS, 0); }
            else { s_editing = !s_editing; draw_list_row(s_sel, 1); }
            break;
        case PAGE_PHONES:                                            /* press = page picker */
            s_picker_from = PAGE_PHONES;
            go(PAGE_PICKER, PICK_PHONES);
            break;
        case PAGE_PICKER:                                            /* press = open the page */
            go(PICK_PAGE[s_sel], 0);
            led_refresh();
            break;
        case PAGE_SETTINGS:
            if (s_sel == SET_OUTPUTS) go(PAGE_OUTLIST, 0);
            else if (s_sel == SET_EQ) go(PAGE_EQLIST, 0);
            else if (s_sel == SET_SOURCE) go(PAGE_SOURCE, s_src == AUDIO_SRC_AES67 ? SRC_ROW_NET : SRC_ROW_USB);
            else if (s_sel == SET_NETWORK) go(PAGE_NETWORK, 0);
            else if (s_sel == SET_APPEAR) go(PAGE_APPEAR, 0);
            else if (s_sel == SET_UPDATE) go(PAGE_UPDATE, 0);
            else { s_picker_from = PAGE_SETTINGS; go(PAGE_PICKER, PICK_SETTINGS); }   /* "< Back" */
            break;
        case PAGE_OUTLIST:                                           /* press = that output's page */
            if (s_sel == OUTL_N) go(PAGE_SETTINGS, SET_OUTPUTS);
            else { s_out = outl_out(s_sel); go(PAGE_OUT, 0); }
            break;
        case PAGE_OUT:                                               /* press = edit / done, Back */
            if (s_or[s_sel] == OR_BACK) go(PAGE_OUTLIST, outl_row(s_out));
            else { s_editing = !s_editing; draw_list_row(s_sel, 1); }
            break;
        case PAGE_EQLIST:
            if (s_sel == EQL_BACK) go(PAGE_SETTINGS, SET_EQ);
            else { s_peq_set = s_sel; go(PAGE_PEQ, Peq_Active(s_peq_set) >= 0 ? PQ_P0 + Peq_Active(s_peq_set) : PQ_ON); }
            break;
        case PAGE_PEQ:                                               /* on/off, load a preset */
            if (s_sel == PQ_ON) { Peq_Toggle(s_peq_set); draw_list_row(s_sel, 1); }
            else if (s_sel == PQ_BACK) go(PAGE_EQLIST, s_peq_set);
            else if (Peq_PresetLoad(s_peq_set, s_sel - PQ_P0) == 0) draw_list_page();   /* "Active" moves */
            break;
        case PAGE_APPEAR:
            if (s_sel == AP_SCREEN) go(PAGE_SCREEN, 0);
            else if (s_sel == AP_RTA) go(PAGE_RTASET, 0);
            else if (s_sel == AP_LEDS) { s_led_grp = LG_TOP; go(PAGE_LEDS, 0); }
            else if (s_sel == AP_DESIGN) { s_theme_before = s_theme; go(PAGE_DESIGN, s_theme); }
            else go(PAGE_SETTINGS, SET_APPEAR);
            break;
        case PAGE_INLIST:
            if (s_sel == INL_BACK) { s_picker_from = PAGE_INLIST; go(PAGE_PICKER, PICK_INLIST); }
            else if (s_sel == INL_FX) { Fx_Toggle(); draw_list_row(s_sel, 1); }
            else { s_input = s_sel - INL_IN1; go(PAGE_INPUT, 0); }
            break;
        case PAGE_INPUT:
            if (s_sel == IN_BACK) go(PAGE_INLIST, INL_IN1 + s_input);
            else { s_editing = !s_editing; draw_list_row(s_sel, 1); }   /* press = start / end editing */
            break;
        case PAGE_LEDS:
        {
            int item = led_item(s_sel);
            int grp = item == LED_G_GLOW ? LG_GLOW : item == LED_G_INCOL ? LG_INCOL :
                      item == LED_G_OUTVU ? LG_OUTVU : item == LED_G_OUTCOL ? LG_OUTCOL : -1;
            if (grp >= 0) { s_led_grp = grp; go(PAGE_LEDS, 0); }
            else if (item == LED_BACK && s_led_grp == LG_TOP) go(PAGE_APPEAR, AP_LEDS);
            else if (item == LED_BACK && s_led_grp == LG_RTACOL) go(PAGE_RTASET, RTA_COL_ROW);
            else if (item == LED_BACK)                                   /* back to the LEDs list, on this group */
            {
                static const uint8_t LINK[LG_COUNT] = { 0, LED_G_GLOW, LED_G_INCOL, LED_G_OUTVU, LED_G_OUTCOL, 0 };
                int row = 0;
                while (row < LG_N[LG_TOP] && LG_TOP_ITEMS[row] != LINK[s_led_grp]) row++;
                s_led_grp = LG_TOP;
                go(PAGE_LEDS, row);
            }
            else if (led_color_ptr(item) && s_editing) { s_editing = 0; draw_list_page(); }   /* title back */
            else { s_editing = !s_editing; draw_list_row(s_sel, 1); }
            break;
        }
        case PAGE_DESIGN:
            if (s_sel >= THEME_COUNT) set_theme(s_theme_before);     /* "< Back": keep the old theme */
            else { set_theme(s_sel); mark_dirty(); }
            led_refresh();
            go(PAGE_APPEAR, AP_DESIGN);
            break;
        case PAGE_UPDATE:
            App_EnterBootloader();                                   /* does not return */
            break;
        case PAGE_SOURCE:                                            /* press = use the selected source */
            s_src = s_sel == SRC_ROW_NET ? AUDIO_SRC_AES67 : AUDIO_SRC_USB;
            SHM.audio_src = (uint32_t)s_src;
            if (s_src_modal) { s_src_modal = 0; go(s_src_ret_page, s_src_ret_sel); }
            else go(PAGE_SETTINGS, SET_SOURCE);
            led_refresh();
            break;
        case PAGE_NETWORK:                                           /* press = toggle the rate */
            s_net96 = !s_net96;
            mark_dirty();
            net_rate_row();
            break;
    }
}

/* Long press: leave the page. List pages act like their "< Back" row (always the last one; the
 * Design page restores the old theme there); the main pages have nothing to go back to. */
void Ui_Back(void)
{
    if (s_paused) return;
    s_last_input = s_now;
    if (s_ss) { s_ss = 0; redraw(); return; }
    if (s_volpop) volpop_end();
    switch (s_page)
    {
        case PAGE_INPUTS: case PAGE_PHONES: case PAGE_RTA:
            return;
        case PAGE_PICKER:                                            /* as the picker timeout */
            go(s_picker_from, s_picker_from == PAGE_SETTINGS ? SET_BACK : s_picker_from == PAGE_INLIST ? INL_BACK : 0);
            return;
        case PAGE_NETWORK: go(PAGE_SETTINGS, SET_NETWORK); return;
        case PAGE_UPDATE:  go(PAGE_SETTINGS, SET_UPDATE); return;
        case PAGE_SOURCE:                                            /* the modal picker needs a choice */
            if (!s_src_modal) go(PAGE_SETTINGS, SET_SOURCE);
            return;
        default:
            s_editing = 0;
            s_sel = list_count() - 1;
            Ui_Button();
            return;
    }
}

/* Audio source decision (every UI tick). A connection counts as present after 2 s and as gone
 * after 5 s, so a flapping Ethernet link (or a USB re-enumeration) does not bring the picker
 * back each time. Changes from outside (console 'Ea<n>') are taken over. */
static int s_usb_p, s_eth_p, s_usb_seen, s_eth_seen;
static uint32_t s_usb_t, s_eth_t, s_src_pub;
static void deb(int *p, int now_on, uint32_t *t, uint32_t now)
{
    if (now_on == *p) { *t = now; return; }
    if ((int32_t)(now - *t) >= (now_on ? 2000 : 5000)) { *p = now_on; *t = now; }
}

static void src_open_modal(void)
{
    if (s_page != PAGE_SOURCE) { s_src_ret_page = s_page == PAGE_PICKER ? PAGE_INPUTS : s_page; s_src_ret_sel = s_sel; }
    if (s_editing) s_editing = 0;
    s_ss = 0;
    s_src_modal = 1;
    s_src = AUDIO_SRC_NONE;
    if (!s_paused) go(PAGE_SOURCE, SRC_ROW_USB);
    else { s_page = PAGE_SOURCE; s_sel = SRC_ROW_USB; }
}

static void src_close_modal(void)
{
    if (!s_src_modal) return;
    s_src_modal = 0;
    if (s_page == PAGE_SOURCE && !s_paused) go(s_src_ret_page, s_src_ret_sel);
}

static void src_tick(uint32_t now)
{
    if (SHM.magic != IPC_MAGIC) return;
    deb(&s_usb_p, (SHM.usb_state & 1u) != 0, &s_usb_t, now);
    deb(&s_eth_p, (SHM.net_flags & NETF_LINK) != 0, &s_eth_t, now);
    if (SHM.audio_src != s_src_pub && SHM.audio_src != AUDIO_SRC_NONE &&
        (SHM.audio_src == AUDIO_SRC_USB || SHM.audio_src == AUDIO_SRC_AES67))
    {
        s_src = (int)SHM.audio_src;                              /* set from outside */
        src_close_modal();
    }
    if (s_usb_p != s_usb_seen || s_eth_p != s_eth_seen)
    {
        s_usb_seen = s_usb_p;
        s_eth_seen = s_eth_p;
        if (s_usb_p && s_eth_p) src_open_modal();
        else
        {
            s_src = s_eth_p ? AUDIO_SRC_AES67 : AUDIO_SRC_USB;
            src_close_modal();
        }
        printf("Audio source: USB %s, Ethernet %s -> %s\r\n", s_usb_p ? "yes" : "no", s_eth_p ? "yes" : "no",
               s_src == AUDIO_SRC_AES67 ? "network (AES67)" : s_src == AUDIO_SRC_USB ? "USB" : "ask (display)");
    }
    SHM.audio_src = (uint32_t)s_src;
    s_src_pub = (uint32_t)s_src;
    SHM.net_rate = s_net96 ? 96000u : 48000u;
    SHM.net_st_ip = s_ip_addr;
    SHM.net_st_mask = s_ip_mask;
    SHM.net_st_gw = s_ip_gw;
    SHM.net_st_mode = s_ip_static ? 2u : 1u;                     /* written last: "published" */
    if (SHM.rx_want_seq != s_rx_seq)                             /* new choice, or the V5F cleared SHM */
    {
        for (int i = 0; i < 32; i++) SHM.rx_want[i] = s_rx_want[i];
        SHM.rx_want_seq = s_rx_seq;
    }
    if (!s_paused && !s_volpop && s_page == PAGE_NETWORK && (int32_t)(now - s_net_drawn_at) >= 1000) net_lines_update();
}

void Ui_Tick(uint32_t now)
{
    s_now = now;
    SHM.rta_src = (uint32_t)s_rta_src;
    SHM.rta_nb = (uint32_t)rta_nb();
    SHM.rta_agc_ms = (uint32_t)s_rta_agc_ms;
    SHM.rta_head = (uint32_t)s_rta_head;
    if (s_dirty && (int32_t)(now - s_dirty_at) >= 2000)          /* save 2 s after the last change */
    {
        s_dirty = 0;
        settings_store();
    }
    Fx_Tick(now);                                                /* input effects: same */
    Peq_Tick(now);                                               /* EQ: RP link + its own save */
    for (int ch = 0; ch < 2; ch++)
    {
        uint32_t raw = s_raw[ch];
        s_raw[ch] = 0;
        float db = to_db(raw);
        if (db > s_lvl_max_db[ch]) s_lvl_max_db[ch] = db;
        led_vu_tick(ch, db, now);
        float lvl = db_to_norm(db);

        if (lvl > s_disp[ch]) s_disp[ch] = lvl;
        else { s_disp[ch] -= DECAY_PER_TICK; if (s_disp[ch] < 0.0f) s_disp[ch] = 0.0f; }

        if (s_disp[ch] > s_peak[ch]) { s_peak[ch] = s_disp[ch]; s_hold_until[ch] = now + PEAK_HOLD_MS; s_peak_step_at[ch] = s_hold_until[ch]; }
        else if ((int32_t)(now - s_hold_until[ch]) >= 0 && (int32_t)(now - s_peak_step_at[ch]) >= 0)
        {
            s_peak[ch] -= 1.0f / N_SEG;
            if (s_peak[ch] < s_disp[ch]) s_peak[ch] = s_disp[ch];
            s_peak_step_at[ch] = now + PEAK_DECAY_MS;
        }
    }
    vis_tick(now);                                               /* chain A L/R VU */
    src_tick(now);
    web_redraw_tick(now);
    vol_publish(now);
    flt_publish(now);
    mon_publish(now);
    trim_publish(now);
    if (!s_paused && !s_volpop && s_page == PAGE_PICKER && (int32_t)(now - s_last_input) >= PICKER_TIMEOUT_MS)
        go(s_picker_from, s_picker_from == PAGE_SETTINGS ? SET_BACK :
                          s_picker_from == PAGE_INLIST ? INL_BACK : 0);       /* picker timed out */
    if ((int32_t)(now - s_led_next) >= 0) { s_led_next = now + 20; led_refresh(); }   /* 50 Hz */
    if (s_volpop_draw)                                           /* volume overlay (not where it is big already) */
    {
        s_volpop_draw = 0;
        if (!s_paused && !(s_volbar_hp && s_page == PAGE_PHONES && !s_ss)) volpop_draw();
    }
    if (s_volpop)
    {
        if (!s_volbar_on || s_paused) volpop_end();              /* same 1 s as the LED bar */
        else return;
    }
    if (!s_paused && !s_ss && s_ss_on && (s_page == PAGE_INPUTS || s_page == PAGE_PHONES) &&
        (int32_t)(now - s_last_input) >= s_ss_delay * 1000)
    {
        s_ss = 1;                                                    /* screensaver on */
        rta_draw_full();
    }
    if (!s_paused && (s_ss || s_page == PAGE_RTA)) { rta_update(); return; }
    if (s_paused || s_page != PAGE_INPUTS) return;

    if (SHM.magic == IPC_MAGIC && SHM.sample_rate && SHM.sample_rate != s_rate_shown) draw_inputs_rate();
    update_meter_row(0);
    update_meter_row(1);
    if ((int32_t)(now - s_lvl_next) >= 0)
    {
        s_lvl_next = now + 200;
        draw_input_level(0);
        draw_input_level(1);
        if ((int32_t)(now - s_lvl_window_end) >= 0)
        {
            s_lvl_window_end = now + 1000;
            s_lvl_max_db[0] = s_lvl_max_db[1] = -200.0f;
        }
    }
}

/* ======================= web settings page (tools/settings.html) ======================= */
/* Protocol lines on the USB console, see main.c web_cmd(). Ui_WebSet() uses the same apply paths
 * as the encoder (relays, NJW1195, RP publish, filter link, LEDs) and marks the settings dirty
 * (saved 2 s later). s_rev counts every change (device or page) so the page can follow. */
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static int jarr(char *b, int n, const char *k, const int *v, int cnt)
{
    int o = snprintf(b, n, "\"%s\":[", k);
    for (int i = 0; i < cnt && o < n; i++) o += snprintf(b + o, n - o, i ? ",%d" : "%d", v[i]);
    if (o < n) o += snprintf(b + o, n - o, "],");
    return o;
}

int Ui_WebGet(char *b, int n)
{
    int o = 0, t[FLT_SETS];
#define J(...) do { if (o < n) o += snprintf(b + o, n - o, __VA_ARGS__); } while (0)
#define JA(k, v, c) do { if (o < n) o += jarr(b + o, n - o, k, v, c); } while (0)
    J("{\"rev\":%lu,\"rate\":%lu,\"theme\":%d,\"vol_line\":%d,\"vol_hp\":%d,",
      (unsigned long)s_rev, (unsigned long)(SHM.magic == IPC_MAGIC ? SHM.sample_rate : 0), s_theme,
      s_vol_line, s_vol_hp);
    JA("mon_amt", s_mon_amt, MON_OUTS); JA("mon_src", s_mon_src, MON_OUTS);
    J("\"net_rate\":%d,", s_net96);
    J("\"ip_mode\":%d,\"ip_addr\":%lu,\"ip_mask\":%lu,\"ip_gw\":%lu,\"ip_now\":%lu,\"ip_now_mask\":%lu,\"ip_now_mode\":%lu,",
      s_ip_static, (unsigned long)s_ip_addr, (unsigned long)s_ip_mask, (unsigned long)s_ip_gw,
      (unsigned long)SHM.net_ip, (unsigned long)SHM.net_mask, (unsigned long)SHM.net_ip_mode);
    JA("out_trim", s_out_trim, TRIM_OUTS);
    JA("in_src", s_in_src, 2); JA("mic_gain", s_mic_gain, 2); JA("hiz_gain", s_hiz_gain, 2); JA("in_pad", s_in_pad, 2); JA("in_48v", s_in_48v, 2);
    JA("route", s_out_route, ROUTE_OUTS); JA("xlr", s_xlr, XLR_COUNT);
    J("\"flt\":[");
    for (int i = 0; i < FLT_SETS; i++) J(i ? ",[%d,%d,%d,%d]" : "[%d,%d,%d,%d]", s_flt[i][0], s_flt[i][1], s_flt[i][2], s_flt[i][3]);
    J("],\"mon_link\":%d,\"pol\":%lu,\"fx\":%d", s_mon_link, (unsigned long)s_pol, Fx_On());
    J(",\"flip\":%d,\"rta_fine\":%d,\"rta_agc\":%d,\"rta_head\":%d", s_flip, s_rta_fine, s_rta_agc_ms, s_rta_head);
    J(",\"flt_link\":%d,\"ss_on\":%d,\"ss_delay\":%d,\"rta_peak\":%d,\"rta_src\":%d,", s_flt_link, s_ss_on,
      s_ss_delay, s_rta_peak_on, s_rta_src);
    J("\"led_bright\":%d,\"led_speed\":%d,\"ph_color\":%d,\"ph_level\":%d,\"gain_color\":%d,\"gain_level\":%d,"
      "\"overlap\":%d,\"ph_pulse\":%d,", s_led_bright, s_led_speed, s_ph_color, s_ph_level, s_gain_color, s_gain_level,
      s_overlap_replace, s_ph_pulse);
    J("\"vis_range\":%d,\"vis_fall\":%d,\"vis_agc\":%d,\"vis_head\":%d,\"vis_weight\":%d,\"vis_peak\":%d,\"vu_col\":[",
      s_vis_range, s_vis_fall_ms, s_vis_agc_ms, s_vis_head, s_vis_weight, s_vis_peak);
    for (int s = 0; s < 3; s++) J(s ? ",[%d,%d,%d,%d]" : "[%d,%d,%d,%d]", s_vu_col[s][0], s_vu_col[s][1], s_vu_col[s][2], s_vu_col[s][3]);
    J("]}");
    (void)t;
#undef J
#undef JA
    return o < n ? o : -1;
}

int Ui_WebMeters(char *b, int n)
{
    int o = 0;
#define J(...) do { if (o < n) o += snprintf(b + o, n - o, __VA_ARGS__); } while (0)
    /* levels in 0.1 dB: inputs = LED VU (peak, with fall-back) + peak hold, outputs = RMS envelope */
    J("{\"rev\":%lu,\"in\":[%d,%d],\"inpk\":[%d,%d],\"out\":[%d,%d],\"rta\":[", (unsigned long)s_rev,
      (int)(s_vu_db[0] * 10.0f), (int)(s_vu_db[1] * 10.0f), (int)(s_vu_pk[0] * 10.0f), (int)(s_vu_pk[1] * 10.0f),
      (int)(s_vis_env[0] * 10.0f), (int)(s_vis_env[1] * 10.0f));
    int ok = SHM.magic == IPC_MAGIC;
    int rnb = ok && SHM.rta_nb_done == 56u ? 56 : 28;         /* bands as the V5F delivered them */
    for (int i = 0; i < rnb; i++) J(i ? ",%u" : "%u", ok ? SHM.rta_lv[i] : 0u);
    J("],\"rtap\":[");
    for (int i = 0; i < rnb; i++) J(i ? ",%u" : "%u", ok ? SHM.rta_pk[i] : 0u);
    /* loudness / correlation blocks (V5F loud.c): "ls" = number of finished 100 ms blocks, "lb" =
     * the last 15 [L dB x100, R dB x100, corr x1000], oldest first (the 16th slot may be in rewrite;
     * 1.5 s covers a background browser tab polling once per second) */
    uint32_t ls = ok ? SHM.loud_seq : 0u;
    J("],\"ls\":%lu,\"lb\":[", (unsigned long)ls);
    uint32_t nb = ls < 15u ? ls : 15u, first = ls - nb;         /* blocks first .. ls-1 */
    for (uint32_t k = 0; k < nb; k++)
    {
        volatile int16_t *q = SHM.loud_blk[(first + k) % 16u];
        J(k ? ",[%d,%d,%d]" : "[%d,%d,%d]", q[0], q[1], q[2]);
    }
    J("],\"gr\":[%d,%d]}", Fx_Gr(0), Fx_Gr(1));              /* input effects: gain reduction, 0.1 dB */
#undef J
    return o < n ? o : -1;
}

/* what a web change needs on the display (full redraws take ~200 ms, so only what is visible) */
enum { WR_ROWS = 1, WR_VOL = 2, WR_PHONES = 4, WR_INPUTS = 8, WR_RTA = 16, WR_ALL = 32 };
static uint8_t s_web_redraw;
static uint32_t s_web_redraw_at;
void Ui_FxChanged(void) { s_rev++; s_web_redraw |= WR_ROWS; }   /* fx.c: saved there */

/* a[] = indices then value. Returns 0 ok, -1 unknown key, -2 bad index / arguments. */
int Ui_WebSet(const char *k, int na, const int *a)
{
#define IS(x) (strcmp(k, x) == 0)
    int v = na ? a[na - 1] : 0, i = na > 1 ? a[0] : -1, j = na > 2 ? a[1] : -1;
    if (na < 1) return -2;
    if (IS("theme")) set_theme(clampi(v, 0, THEME_COUNT - 1));
    else if (IS("vol_line")) { s_vol_line = clampi(v, VOL_MUTE, 0); volbar_show(0); }
    else if (IS("vol_hp")) { s_vol_hp = clampi(v, VOL_MUTE, 0); volbar_show(1); }
    else if (IS("net_rate")) s_net96 = v != 0;
    else if (IS("ip_mode")) s_ip_static = v != 0;
    else if (IS("ip_addr") || IS("ip_gw"))
    {
        uint32_t u = (uint32_t)v, a0 = u >> 24;                 /* the console parses it as unsigned 32 bit */
        int unicast = a0 != 0 && a0 != 127 && a0 < 224;
        if (IS("ip_addr")) { if (!unicast) return -2; s_ip_addr = u; }
        else { if (u && !unicast) return -2; s_ip_gw = u; }
    }
    else if (IS("ip_mask"))
    {
        uint32_t u = (uint32_t)v, h = ~u;
        if ((h & (h + 1u)) || __builtin_popcount(u) < 8 || __builtin_popcount(u) > 30) return -2;
        s_ip_mask = u;
    }
    else if (IS("mon_amt") || IS("mon_src"))
    {
        if (i < 0 || i >= MON_OUTS) return -2;
        if (IS("mon_amt")) s_mon_amt[i] = clampi(v, 0, 100); else s_mon_src[i] = clampi(v, 0, 2);
        s_mon_dirty |= 1u << i;
        if (IS("mon_amt") && mon_linked(i)) { s_mon_amt[i ^ 1] = s_mon_amt[i]; s_mon_dirty |= 1u << (i ^ 1); }
    }
    else if (IS("out_trim"))
    {
        if (i < 0 || i >= TRIM_OUTS) return -2;
        s_out_trim[i] = clampi(v, TRIM_MIN, TRIM_MAX);
        s_trim_dirty |= 1u << i;
    }
    else if (IS("mon_link"))
    {
        uint8_t nl = (uint8_t)(v & 0x0F), on = (uint8_t)(nl & ~s_mon_link);
        for (int p = 0; p < 4; p++)
            if ((on >> p) & 1u)                                  /* link on: the right one copies the left */
            {
                s_mon_amt[2 * p + 1] = s_mon_amt[2 * p];
                s_mon_dirty |= 1u << (2 * p + 1);
            }
        s_mon_link = nl;
    }
    else if (IS("in_src") || IS("mic_gain") || IS("hiz_gain") || IS("in_48v"))
    {
        if (i < 0 || i > 1) return -2;
        if (IS("in_src")) { s_in_src[i] = v == 2 ? 2 : 1; input_apply(i); }
        else if (IS("mic_gain")) { s_mic_gain[i] = clampi(v, MIC_MIN, MIC_MAX); input_apply(i); }
        else if (IS("hiz_gain")) { s_hiz_gain[i] = clampi(v, HIZ_MIN, HIZ_MAX); input_apply(i); }
        else input_set_48v(i, v != 0);                          /* the page asks for confirmation */
    }
    else if (IS("route")) { if (i < 0 || i >= ROUTE_OUTS) return -2; s_out_route[i] = clampi(v, 0, ROUTE_MAX); }
    else if (IS("pol")) s_pol = (uint32_t)v & 0xFFFu;
    else if (IS("xlr"))
    {
        if (i < 0 || i >= XLR_COUNT) return -2;
        v = clampi(v, 0, 4);
        int relay = (v != 0) != (s_xlr[i] != 0);
        s_xlr[i] = v;
        if (relay) xlr_apply(i);
    }
    else if (IS("flt"))
    {
        if (i < 0 || i >= FLT_SETS || j < 0 || j > 3) return -2;
        s_flt[i][j] = (uint8_t)clampi(v, 0, (j & 1) ? 3 : 120);
        s_flt_dirty |= 1u << i;
        if (i < 8 && ((s_flt_link >> (i / 2)) & 1))           /* linked pair: partner follows */
        {
            for (int q = 0; q < 4; q++) s_flt[i ^ 1][q] = s_flt[i][q];
            s_flt_dirty |= 1u << (i ^ 1);
        }
    }
    else if (IS("flt_link"))
    {
        uint8_t nl = (uint8_t)(v & 0x0F), on = (uint8_t)(nl & ~s_flt_link);
        for (int p = 0; p < 4; p++)
            if ((on >> p) & 1u)                                  /* link on: the right one copies the left */
            {
                for (int q = 0; q < 4; q++) s_flt[2 * p + 1][q] = s_flt[2 * p][q];
                s_flt_dirty |= 1u << (2 * p + 1);
            }
        s_flt_link = nl;
    }
    else if (IS("ss_on")) s_ss_on = v != 0;
    else if (IS("ss_delay")) s_ss_delay = clampi((v + 2) / 5 * 5, 5, 300);
    else if (IS("rta_peak")) s_rta_peak_on = v != 0;
    else if (IS("rta_src")) s_rta_src = v != 0;
    else if (IS("flip")) { s_flip = v != 0; apply_flip(); }
    else if (IS("rta_fine")) s_rta_fine = v != 0;
    else if (IS("rta_agc")) s_rta_agc_ms = clampi((v + 25) / 50 * 50, 0, 5000);
    else if (IS("rta_head")) s_rta_head = clampi(v, 0, 24);
    else if (IS("led_bright")) s_led_bright = clampi(v, 0, 100);
    else if (IS("led_speed")) s_led_speed = clampi(v, 0, 2);
    else if (IS("ph_color")) s_ph_color = v & 0xFFFFFF;
    else if (IS("ph_level")) s_ph_level = clampi(v, 0, 100);
    else if (IS("gain_color")) s_gain_color = v & 0xFFFFFF;
    else if (IS("gain_level")) s_gain_level = clampi(v, 0, 100);
    else if (IS("overlap")) s_overlap_replace = v != 0;
    else if (IS("ph_pulse")) s_ph_pulse = clampi(v, 0, 3);
    else if (IS("vis_range")) s_vis_range = clampi(v & ~1, 10, 40);
    else if (IS("vis_fall")) { s_vis_fall_ms = clampi((v + 5) / 10 * 10, 0, 1000); vis_coeffs(); }
    else if (IS("vis_agc")) { s_vis_agc_ms = clampi((v + 25) / 50 * 50, 0, 5000); vis_coeffs(); }
    else if (IS("vis_head")) s_vis_head = clampi(v, 0, 12);
    else if (IS("vis_weight")) s_vis_weight = clampi(v, 0, 2);
    else if (IS("vis_peak")) s_vis_peak = v != 0;
    else if (IS("vu_col"))
    {
        if (i < 0 || i > 2 || j < 0 || j > 3) return -2;
        s_vu_col[i][j] = j < 2 ? (v & 0xFFFFFF) : clampi(v, 0, 100);
    }
    else return -1;
    uint8_t w = WR_ROWS;                                         /* list pages: their visible rows */
    if (IS("theme") || IS("flip")) w = WR_ALL;                   /* whole screen redrawn */
    else if (IS("vol_line")) w |= WR_VOL;
    else if (IS("vol_hp")) w |= WR_PHONES;
    else if (IS("in_src") || IS("in_48v")) w |= WR_INPUTS;   /* gain: not on the Recording page */
    else if ((IS("vu_col") && i == 2) || IS("rta_peak") || IS("rta_fine")) w |= WR_RTA;
#undef IS
    mark_dirty();
    s_web_redraw |= w;                                           /* screen follows (rate-limited in Ui_Tick) */
    return 0;
}

uint32_t Ui_WebRev(void) { return s_rev; }

void Ui_WebRxWant(const char *name)
{
    while (*name == ' ') name++;
    strncpy(s_rx_want, name, sizeof(s_rx_want) - 1);
    s_rx_want[sizeof(s_rx_want) - 1] = 0;
    for (int n = (int)strlen(s_rx_want); n > 0 && (s_rx_want[n - 1] == ' ' || s_rx_want[n - 1] == '\r'); n--) s_rx_want[n - 1] = 0;
    s_rx_seq++;
    mark_dirty();
}

static int jstr(char *b, int n, volatile const char *s, int max)   /* JSON string, escaped */
{
    int o = 0;
    if (o < n) b[o++] = '"';
    for (int i = 0; i < max && s[i] && o < n - 7; i++)
    {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') { b[o++] = '\\'; b[o++] = (char)c; }
        else if (c < 32) o += snprintf(b + o, n - o, "\\u%04x", c);
        else b[o++] = (char)c;
    }
    if (o < n) b[o++] = '"';
    return o;
}

/* {"want":"..","rate":48,"active":0|1,"list":[{"n":"..","ch":2,"r":48,"v":3,"on":1},...]} - v: 1 SAP, 2 RAVENNA */
int Ui_WebRxList(char *b, int n)
{
    int o = 0;
#define J(...) do { if (o < n) o += snprintf(b + o, n - o, __VA_ARGS__); } while (0)
    J("{\"want\":");
    o += jstr(b + o, n - o, s_rx_want, 32);
    J(",\"rate\":%d,\"active\":%d,\"list\":[", s_net96 ? 96 : 48, SHM.audio_src == AUDIO_SRC_AES67);
    uint32_t cnt = SHM.magic == IPC_MAGIC ? SHM.rxl_n : 0u;
    if (cnt > 20u) cnt = 20u;
    for (uint32_t i = 0; i < cnt && o < n - 80; i++)
    {
        J(i ? ",{\"n\":" : "{\"n\":");
        o += jstr(b + o, n - o, SHM.rxl[i].name, 32);
        J(",\"ch\":%u,\"r\":%u,\"v\":%u,\"on\":%u}", SHM.rxl[i].ch, SHM.rxl[i].rate_k, SHM.rxl[i].via, SHM.rxl[i].flags & 1u);
    }
    J("]}");
#undef J
    return o < n ? o : -1;
}

static void web_redraw_tick(uint32_t now)
{
    if (!s_web_redraw || (int32_t)(now - s_web_redraw_at) < 100) return;
    uint8_t w = s_web_redraw;
    s_web_redraw = 0;
    s_web_redraw_at = now;
    led_refresh();
    if (s_paused || s_volpop) return;                            /* overlay: full redraw when it ends */
    if (s_ss || s_page == PAGE_RTA) { if (w & (WR_RTA | WR_ALL)) rta_draw_full(); return; }
    if (w & WR_ALL) { if (!s_editing && !s_mon_edit) redraw(); return; }
    switch (s_page)
    {
        case PAGE_INPUTS:
            if (w & WR_INPUTS) for (int ch = 0; ch < 2; ch++) { draw_input_info(ch); draw_input_level(ch); }   /* info rows only */
            if (w & WR_VOL) draw_inputs_vol();
            break;
        case PAGE_PHONES:
            if (w & WR_PHONES) draw_phones_value();
            break;
        case PAGE_NETWORK:
            net_rate_row();                                      /* rate changed from the web page */
            break;
        case PAGE_PICKER: case PAGE_UPDATE:
            break;
        case PAGE_OUT:                                           /* XLR switched Line <-> AES from the web */
            if (!s_editing && outl_out(outl_row(s_out)) != s_out)
            {
                s_out = outl_out(outl_row(s_out));
                out_rows_build();
                if (s_sel >= s_or_n) s_sel = s_or_n - 1;
                draw_list_page();
                break;
            }
            /* fall through */
        default:                                                 /* list pages: rows on screen */
            if (!s_editing)
                for (int r = s_scroll; r < s_scroll + LIST_VISIBLE && r < list_count(); r++)
                    if (list_row_sig(r) != s_row_sig[r - s_scroll]) draw_list_row(r, 1);   /* changed rows only */
            break;
    }
}