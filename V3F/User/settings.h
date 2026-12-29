#ifndef SETTINGS_H
#define SETTINGS_H
#include <stdint.h>

/* Persistent user settings in code flash at SETTINGS_ADDR (bootflag.h): one erase page used
 * as 256-byte slots, each save appends a slot (CRC-checked), the page is erased only when
 * it is full -> page/256 saves per erase cycle. Outside the application areas, so firmware
 * updates over the bootloader keep it. */

typedef struct
{
    uint8_t theme;
    uint8_t led_level;
    uint8_t in_src[2];        /* 1 = Mic, 2 = Hi-Z */
    int8_t  in_gain[2];       /* NJW volume, half-dB (hardware state; the user gains are mic_gain/hiz_gain) */
    uint8_t in_pad[2];        /* pad relay state (automatic since 0.11.0) */
    uint8_t in_48v[2];        /* saved and restored at power-up */
    uint8_t led_bright;       /* % (added later: 0xFF in older records -> default) */
    uint8_t led_speed;        /* LED VU fall speed 0..2 (added later, same rule) */
    uint8_t ph_color;         /* LED phantom glow colour index (added later, same rule) */
    uint8_t ph_level;         /* % of the LED brightness */
    uint8_t gain_color;       /* LED gain bar colour index */
    uint8_t gain_level;       /* % */
    uint8_t led_overlap;      /* gain bar over phantom glow: 0 mix, 1 replace (0xFF older -> mix) */
    uint8_t out_route[8];     /* DAC output -> USB playback ch 1..8, 9..12 = mono 1+2 .. 7+8, 0 = off (0xFF older -> 1:1) */
    uint8_t vol_line;         /* Line 1-6 volume, attenuation in half-dB: 0 = 0 dB .. 160 = -80 dB, 161 = mute */
    uint8_t vol_hp;           /* headphone volume, same coding (0xFF older -> default) */
    uint8_t mon_mix;          /* headphone direct monitor: input share 0..100 % (0xFF older -> 0) */
    uint8_t xlr_mode[4];      /* XLR 1-4: 0 = Line, 1..4 = AES with USB pair 1/2..7/8 (0xFF older -> Line) */
    uint8_t ss_on;            /* RTA screensaver on/off (0xFF older -> on) */
    uint8_t ss_delay;         /* screensaver delay in 5 s units, 1..60 (0xFF older -> 2 = 10 s) */
    uint8_t rta_peak;         /* RTA peak-hold markers on/off (0xFF older -> on) */
    uint8_t rta_src;          /* RTA source 0 = USB 1/2, 1 = inputs (0xFF older -> USB) */
    uint8_t flt[12][4];       /* filter sets (Line 1-6, Phones L/R, AES 1-4): hp idx, hp slope, lp idx,
                               * lp slope; idx 0..120 = 20 Hz * 2^(i/12), slope 0 off / 1 6 / 2 12 / 3 24 dB
                               * (0xFF older -> off, 80 Hz) */
    uint8_t flt_link;         /* bit p: pair p linked (Line 1/2, 3/4, 5/6, Phones) (0xFF older -> none) */
    uint8_t vis_range;        /* chain A L/R VU window per half in dB, 10..40 (0xFF older -> 20) */
    uint8_t vis_res1, vis_res2;   /* unused (were the 4-step fall-back / auto-gain choices) */
    uint8_t vis_fall10;       /* chain A fall-back time in 10 ms, 0 = off .. 100 (0xFF older -> 8 = 80 ms) */
    uint8_t vis_agc50;        /* chain A auto-gain time in 50 ms, 0 = off .. 100 (0xFF older -> 10 = 500 ms) */
    uint8_t vis_peak;         /* chain A peak-hold LED on/off (0xFF older -> on) */
    uint8_t vis_weight;       /* chain A level: 0 full band, 1 mix (bass +6 dB), 2 bass only (0xFF older -> mix) */
    uint8_t vis_head;         /* chain A headroom above the auto-gain reference, dB 0..12 (0xFF older -> 6) */
    uint8_t vu_col[2][4];     /* VU colours [0] inputs (B/C), [1] output (A): top colour, bottom colour
                               * (LED colour index), fade length %, fade start % (0xFF older -> default) */
    uint8_t rta_col[4];       /* RTA bar colours, same coding as vu_col (0xFF older -> default) */
    uint8_t col_ver;          /* 1 = col_rgb valid (0xFF older -> colours from the palette indices above) */
    uint8_t col_rgb[8][3];    /* free colours R,G,B: 48V glow, gain bar, input VU top/bottom, output VU
                               * top/bottom, RTA top/bottom (the index fields above are no longer used) */
    uint8_t mon_mask[2];      /* (until 2026-11-15) direct monitor outputs, 12-bit mask lo/hi: bit 0..7 Line 1-6 / Phones L/R,
                               * 8..11 AES 1-4 (0xFFFF older -> Phones only) */
    uint8_t mon_ver;          /* 1 = mon_amt/mon_src valid (0xFF older -> from mon_mix + mon_mask) */
    uint8_t mon_amt[12];      /* direct monitor per output (Line 1-6, Phones L/R, AES 1-4): input share 0..100 % */
    uint8_t mon_src[12];      /* input mixed in: 0 = In 1 + In 2, 1 = In 1, 2 = In 2 */
    uint8_t net_rate;         /* network-audio sample rate: 0 = 48 kHz, 1 = 96 kHz (0xFF older -> 48 kHz) */
    uint8_t ph_pulse;         /* LED phantom glow pulse: 0 off, 1 slow, 2 normal, 3 fast (0xFF older -> off) */
    uint8_t mon_link;         /* bit p: monitor mix of pair p linked (Line 1/2, 3/4, 5/6, Phones) (0xFF older -> none) */
    uint8_t flip;             /* device upside down: display rotated 180 deg, LED rings turned by half (0xFF older -> off) */
    uint8_t rta_fine;         /* RTA bands: 0 = 28, 1 = 56 (0xFF older -> 28) */
    uint8_t out_trim[10];     /* output level trim Line 1-6, AES 1-4: 0.5 dB steps + 128 (-40..+10 dB; 0xFF older -> 0 dB) */
    uint8_t rta_agc50;        /* RTA auto-gain time in 50 ms, 0 = off .. 100 (0xFF older -> 40 = 2 s) */
    uint8_t rta_head;         /* RTA headroom above the loudest band, dB 0..24 (0xFF older -> 6) */
    uint8_t pol[2];           /* polarity invert, 12-bit mask lo/hi: bit 0..7 Line 1-6 / Phones L/R, 8..11 AES 1-4
                               * (hi byte 0xFF older -> none) */
    uint8_t mic_gain[2];      /* Mic total gain (preamp + NJW, pad automatic), half-dB 0..143 (0xFF older -> from in_gain/in_pad) */
    uint8_t hiz_gain[2];      /* Hi-Z gain, half-dB + 128, -12..63 (0xFF older -> from in_gain or 0 dB) */
    uint8_t ip_ver;           /* 1 = ip_* valid (0xFF older -> automatic address) */
    uint8_t ip_mode;          /* 0 = automatic (DHCP, 169.254 fallback), 1 = static */
    uint8_t ip_addr[4];       /* static address, a.b.c.d */
    uint8_t ip_pfx;           /* static netmask as prefix length 8..30 */
    uint8_t ip_gw[4];         /* static gateway (0.0.0.0 = none) */
    uint8_t rx_ver;           /* 1 = rx_want valid (0xFF older -> automatic) */
    char    rx_want[32];      /* network receive stream: "" automatic, "-" off, else the session name */
} app_settings_t;

int  Settings_Load(app_settings_t *s);        /* 0 = found */
int  Settings_Save(const app_settings_t *s);  /* 0 = written and verified */

/* generic record store (settings.c): one erase page at addr, slots of 'slot' bytes (256 / 512 /
 * 1024), payload len <= slot - 16 */
int  Rec_Load(uint32_t addr, uint32_t slot, uint32_t magic, void *d, uint32_t len);
int  Rec_Save(uint32_t addr, uint32_t slot, uint32_t magic, const void *d, uint32_t len);

#endif
