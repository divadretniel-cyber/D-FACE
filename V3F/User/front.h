#ifndef FRONT_H
#define FRONT_H
#include <stdint.h>

/* Front panel + input board peripherals driven by the MCU (bring-up):
 *   WS2812 (XL-1010) chains A/B/C on PC6/PC7/PC8 = TIM3_CH1..3 (AF2), DMA2 ch1..3, 36 LEDs each
 *   ST7789V2 1.69" 240x280 on SPI1: SCK PA5, MOSI PA7 (AF5), CS PA4, DC PA6, RES PA3
 *   NJW1195A volume/selector (differential mode): LATCH PB12, CLOCK PB13, DATA PB15 (bit-banged) */

#define LED_CHAINS      3
#define LED_PER_CHAIN   36
#define LED_MAX_LEVEL   64      /* brightness cap per colour (0..255): 108 LEDs full white = 1.6 A */

void     Led_Init(void);
void     Led_Set(int chain, int idx, uint8_t r, uint8_t g, uint8_t b);
void     Led_Set16(int chain, int idx, uint16_t r, uint16_t g, uint16_t b);   /* 8.8 fixed point (256 = 1 step) */
void     Led_Fill(uint8_t r, uint8_t g, uint8_t b);
int      Led_Show(void);                /* publish the values set since the last call (non-blocking) */
uint32_t Led_FrameCount(void);          /* frames sent so far (stream check) */
void     Led_SetFlip(int on);           /* device upside down: every LED ring turned by half a ring */
void     Led_SetDither(int on);         /* temporal dithering on (default) / off (diagnostics) */
void     Led_SetPause(int us);          /* idle time between frames in us (100..20000), sets the rate */void     Led_Pattern(int n);            /* 0 off, 1 red, 2 green, 3 blue, 4 white, 5 rainbow, 6 index markers */
uint32_t Led_TimerClockHz(void);

int      Lcd_Init(void);                /* reset + init, 0 = OK */
void     Lcd_Fill(uint16_t rgb565);
void     Lcd_Rect(int x, int y, int w, int h, uint16_t rgb565);
void     Lcd_TestPattern(int n);        /* 0 red, 1 green, 2 blue, 3 white, 4 bars + 1-px frame, 5 geometry */
void     Lcd_Blit(int x, int y, int w, int h, const uint16_t *px);   /* w*h RGB565 pixels, row-major */
void     Lcd_SetOrientation(int mode);  /* 0 landscape 280x240 (default), 1 landscape 180, 2 portrait, 3 portrait 180 */
int      Lcd_Width(void);
int      Lcd_Height(void);
#define  LCD_W (Lcd_Width())
#define  LCD_H (Lcd_Height())

/* NJW1195A: sel 0 = mute, 1 = input 1 (mic preamp), 2 = input 2 (Hi-Z/TRS).
 * ch 'A' = ADC input 2 (jack 2), 'B' = ADC input 1 (jack 1). vol_halfdb: +63 = +31.5 dB ... -190 = -95 dB, <-190 = mute */
void     Njw_Init(void);                /* both channels: input 1, 0 dB */
void     Njw_Select(char ch, int sel);
void     Njw_Volume(char ch, int vol_halfdb);
void     Njw_Write(uint16_t word);
int      Njw_GetVolume(char ch);
int      Njw_GetSelect(char ch);

#endif
