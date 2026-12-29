#ifndef UI_H
#define UI_H
#include <stdint.h>

/* Front-panel UI on the ST7789 (landscape 280x240). Style follows the USB_Test project's
 * vu_meter_ui_spec.md: centered title, rounded cards, 20-segment LUT meters with peak hold,
 * Selawik Bold anti-aliased text (font_aa4.h, tools/gen_font_aa4.py), five colour themes (section 12).
 *
 * Pages:
 *   Inputs - meters for ADC input 1 and 2 (dBFS scale, 3 dB per segment, -60..0 dBFS) plus a
 *            card with the NJW1195 source and held peak of each input. Turn = Line 1-6 volume
 *            (-80..0 dB, mute; shown top right and on WS2812 chain A). Press = page picker.
 *   Headphones - headphone volume as a large number; turn = volume (chain A shows it).
 *            Below it the direct monitor crossfade USB <-> In1 + In2. Press = mix mode
 *            (turn = crossfade, back to volume after 4 s idle), press again = page picker.
 *   RTA - 28-band spectrum (V5F FFT) over the whole panel; press = page picker.
 *   Pages (picker) - Inputs / Headphones / RTA / Settings: turn = choose, press = open; returns
 *            to the previous page after 4 s without input.
 *   Screensaver - after Settings -> Screen -> Delay without input on Inputs/Headphones the RTA
 *            replaces the display; the next turn/press only dismisses it.
 *   Settings - list: Input 1/2, Routing, LEDs, Design, Update, < Back (= page picker).
 *   Design - theme list (Dark/Cyan/Amber/Light/Synth/< Back). Turning previews a theme live,
 *            press applies it (or restores the old one on "< Back").
 *   Update - confirmation: press = restart into the USB bootloader, turn = cancel. */

void Ui_Init(void);                         /* draws the Inputs page */
void Ui_FeedInRms(int ch, float mean_sq);  /* ch 0/1: 20 ms mean square re full scale (level number) */
void Ui_FeedPeak(int ch, uint32_t peak24);  /* ch 0/1: |sample| peak (0..0x7FFFFF) from the RP */
void Ui_Tick(uint32_t now_ms);              /* call every ~10 ms */
void Ui_Encoder(int steps, uint32_t dt_ms);  /* detents (+ = clockwise), ms since the previous step */
void Ui_Button(void);                       /* encoder switch: short press (on release) */
void Ui_Back(void);                         /* encoder switch held 600 ms: leave the page */
void Ui_Pause(int on);                      /* 1 = leave the display alone (test patterns), 0 = redraw UI */
int  Ui_Paused(void);
int  Ui_LedLevel(void);
void Ui_FeedRms(int ch, uint32_t mean_sq, uint32_t mean_sq_lo);   /* Line 1/2 full / bass -> chain A VU */
void Ui_SetFilter(int set, int hp_idx, int hp_slope, int lp_idx, int lp_slope);   /* console 'Q' */                     /* 0..36, chain A (volume bar of the current page) */

/* web settings page (tools/settings.html, protocol in main.c web_cmd) */
int      Ui_WebGet(char *buf, int n);                     /* settings as JSON, length or -1 */
int      Ui_WebMeters(char *buf, int n);                  /* meters + RTA as JSON */
int      Ui_WebSet(const char *key, int na, const int *a); /* indices..., value; 0 ok, -1 key, -2 args */
uint32_t Ui_WebRev(void);
int      Ui_WebRxList(char *buf, int n);                  /* receivable streams + choice as JSON, length or -1 */
void     Ui_WebRxWant(const char *name);                  /* "" automatic, "-" off, else a session name */

/* Provided by main.c: request the USB bootloader (bootflag.h) and reset. Does not return. */
void App_EnterBootloader(void);

#endif
