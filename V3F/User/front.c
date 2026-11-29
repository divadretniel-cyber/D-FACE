/*
 * front.c - bring-up drivers for the front panel and the input board (see front.h).
 */
#include <string.h>
#include "debug.h"
#include "front.h"

/* ======================= WS2812 (TIM3 PWM + DMA2) ======================= */
/* One PWM period per bit (1.25 us). Each channel has its own DMA (TIM3_CHx compare
 * request) that writes the NEXT bit's compare value into the preloaded CHxCVR.
 * The last entry is 0 -> line stays low afterwards (reset/latch = idle low). */
/* One dummy LED (24 zero bits) after the real ones: the last real LED's last byte (blue)
 * did not always arrive completely - the dummy absorbs whatever is cut at the end. */
/* Temporal dithering: values are 8.8 fixed point. The frames are streamed continuously, driven by
 * interrupts (~545 frames/s, see below); each frame every channel sends floor(value + error)
 * and keeps the remainder (first-order sigma-delta), so on average the LED shows the fractional
 * value - e.g. 0.3 of the lowest step. Led_Show() only copies the new values for the stream. */
#define LED_BITS     ((LED_PER_CHAIN + 1) * 24)
/* Each frame uses exactly the waveform of the original blocking driver (flicker-free): data + end
 * marker, TIM3 runs on for 80 us, then TIM3 and the DMA are switched off and the lines idle low.
 * The XL-1010s flickered whenever the reset time was fed by DMA writes into the timer (tested
 * 2026-11-16), and at ~650 frames/s. The pause is timed by TIM4 (one-shot, 1 MHz, unused by both
 * cores - V5F has TIM7, V3F TIM6). With this clean waveform 350 and 545 frames/s both looked
 * steady (tested 2026-11-16); default 500 us idle = ~545 frames/s. */
#define LED_RESET    1                          /* zero slot after the end marker: LED_SLOTS even */
#define LED_TAIL_US  80                         /* TIM3 runs on after the data (as before) */
#define LED_PAUSE_DEF 500                       /* idle us before the next frame */
#define LED_SLOTS    (LED_BITS + 1 + LED_RESET)

static uint16_t s_rgb[LED_CHAINS][LED_PER_CHAIN][3];     /* written by Led_Set*  */
static uint16_t s_front[LED_CHAINS][LED_PER_CHAIN][3];   /* read by the stream   */
static uint8_t  s_err[LED_CHAINS][LED_PER_CHAIN][3];     /* dither remainders    */
static uint16_t s_pwm[LED_CHAINS][LED_SLOTS] __attribute__((aligned(4)));
static uint16_t s_lut[LED_MAX_LEVEL + 1][8] __attribute__((aligned(4)));   /* byte -> 8 PWM slots, MSB first */
static volatile uint32_t s_frames;
static int s_streaming;
static int s_dither = 1;                                  /* 0: plain rounding (diagnostics) */
static int s_pause_us = LED_PAUSE_DEF;
static volatile int s_phase;                              /* 0 data, 1 tail, 2 idle */
static uint32_t s_timclk;
static uint16_t s_arr, s_t0h, s_t1h;

static DMA_Channel_TypeDef *const s_led_dma[LED_CHAINS] = { DMA2_Channel1, DMA2_Channel2, DMA2_Channel3 };
static const uint8_t s_led_mux[LED_CHAINS] = { DMA_MuxChannel9, DMA_MuxChannel10, DMA_MuxChannel11 };
static const uint8_t s_led_req[LED_CHAINS] = { 14, 15, 16 };          /* TIM3_CH1..3 (RM table 10-2) */

uint32_t Led_TimerClockHz(void) { return s_timclk; }

void Led_Init(void)
{
    RCC_HB1PeriphClockCmd(RCC_HB1Periph_TIM3, ENABLE);
    RCC_HBPeriphClockCmd(RCC_HBPeriph_DMA2, ENABLE);

    /* measure the TIM3 kernel clock against the SysTick delay */
    TIM_TimeBaseInitTypeDef tb = {0};
    tb.TIM_Prescaler = 0;
    tb.TIM_Period = 0xFFFF;
    tb.TIM_ClockDivision = TIM_CKD_DIV1;
    tb.TIM_CounterMode = TIM_CounterMode_Up;
    TIM_TimeBaseInit(TIM3, &tb);
    TIM_PrescalerConfig(TIM3, 99, TIM_PSCReloadMode_Immediate);    /* /100 so 1 ms fits in 16 bit */
    TIM_SetCounter(TIM3, 0);
    TIM_Cmd(TIM3, ENABLE);
    Delay_Us(1000);
    uint16_t n = TIM_GetCounter(TIM3);
    TIM_Cmd(TIM3, DISABLE);
    s_timclk = (uint32_t)n * 100u * 1000u;

    s_arr = (uint16_t)((s_timclk + 400000u) / 800000u - 1u);       /* 1.25 us */
    s_t0h = (uint16_t)((s_timclk / 1000u) * 35u / 100000u);        /* 0.35 us */
    s_t1h = (uint16_t)((s_timclk / 1000u) * 75u / 100000u);        /* 0.75 us */

    for (int v = 0; v <= LED_MAX_LEVEL; v++)
        for (int b = 0; b < 8; b++)
            s_lut[v][b] = (v & (0x80 >> b)) ? s_t1h : s_t0h;

    /* TIM4: one-shot microsecond timer for the frame pause (same bus clock as TIM3) */
    RCC_HB1PeriphClockCmd(RCC_HB1Periph_TIM4, ENABLE);
    TIM_TimeBaseInitTypeDef t4 = {0};
    t4.TIM_Prescaler = (uint16_t)((s_timclk + 500000u) / 1000000u - 1u);
    t4.TIM_Period = 1000;
    t4.TIM_ClockDivision = TIM_CKD_DIV1;
    t4.TIM_CounterMode = TIM_CounterMode_Up;
    TIM_TimeBaseInit(TIM4, &t4);
    TIM_SelectOnePulseMode(TIM4, TIM_OPMode_Single);
    TIM_ClearITPendingBit(TIM4, TIM_IT_Update);
    TIM_ITConfig(TIM4, TIM_IT_Update, ENABLE);

    tb.TIM_Prescaler = 0;
    tb.TIM_Period = s_arr;
    TIM_TimeBaseInit(TIM3, &tb);
    TIM_ARRPreloadConfig(TIM3, ENABLE);

    TIM_OCInitTypeDef oc = {0};
    oc.TIM_OCMode = TIM_OCMode_PWM1;
    oc.TIM_OutputState = TIM_OutputState_Enable;
    oc.TIM_Pulse = 0;
    oc.TIM_OCPolarity = TIM_OCPolarity_High;
    TIM_OC1Init(TIM3, &oc);
    TIM_OC2Init(TIM3, &oc);
    TIM_OC3Init(TIM3, &oc);
    TIM_OC1PreloadConfig(TIM3, TIM_OCPreload_Enable);
    TIM_OC2PreloadConfig(TIM3, TIM_OCPreload_Enable);
    TIM_OC3PreloadConfig(TIM3, TIM_OCPreload_Enable);

    GPIO_PinAFConfig(GPIOC, GPIO_PinSource6, GPIO_AF2);
    GPIO_PinAFConfig(GPIOC, GPIO_PinSource7, GPIO_AF2);
    GPIO_PinAFConfig(GPIOC, GPIO_PinSource8, GPIO_AF2);
    GPIO_InitTypeDef g = {0};
    g.GPIO_Pin = GPIO_Pin_6 | GPIO_Pin_7 | GPIO_Pin_8;
    g.GPIO_Mode = GPIO_Mode_AF_PP;
    g.GPIO_Speed = GPIO_Speed_Very_High;
    GPIO_Init(GPIOC, &g);

    for (int c = 0; c < LED_CHAINS; c++)
        DMA_MuxChannelConfig(s_led_mux[c], s_led_req[c]);

    Led_Fill(0, 0, 0);
    Led_Show();
}

/* Below 1/4 step the dither would light a channel less than ~136 times/s at ~545 frames/s:
 * visible flicker. Such values are raised to 1/4 step. */
#define LED_MIN_FRAC 64u

static uint16_t led_lim(uint16_t v)
{
    const uint16_t cap = LED_MAX_LEVEL << 8;
    return v > cap ? cap : (v && v < LED_MIN_FRAC) ? LED_MIN_FRAC : v;
}

/* Device upside down: the LEDs are rings (around the inputs and the encoder), so turning the
 * unit by 180 deg rotates each ring by half a turn - shift by half a ring, same direction. */
static int s_led_flip;
void Led_SetFlip(int on) { s_led_flip = on != 0; }

void Led_Set16(int chain, int idx, uint16_t r, uint16_t g, uint16_t b)
{
    if (chain < 0 || chain >= LED_CHAINS || idx < 0 || idx >= LED_PER_CHAIN) return;
    if (s_led_flip) idx = (idx + LED_PER_CHAIN / 2) % LED_PER_CHAIN;
    s_rgb[chain][idx][0] = led_lim(r);
    s_rgb[chain][idx][1] = led_lim(g);
    s_rgb[chain][idx][2] = led_lim(b);
}

void Led_Set(int chain, int idx, uint8_t r, uint8_t g, uint8_t b)
{
    Led_Set16(chain, idx, (uint16_t)(r << 8), (uint16_t)(g << 8), (uint16_t)(b << 8));
}

uint32_t Led_FrameCount(void) { return s_frames; }

void Led_Fill(uint8_t r, uint8_t g, uint8_t b)
{
    for (int c = 0; c < LED_CHAINS; c++)
        for (int i = 0; i < LED_PER_CHAIN; i++)
            Led_Set(c, i, r, g, b);
}

/* One frame: stop the previous one (its tail is the low reset time), dither + encode, restart.
 * Runs in the DMA interrupt (and once from Led_Show to start the stream). */
static void led_frame(void)
{
    static volatile uint16_t *const ccr[LED_CHAINS] = { &TIM3->CH1CVR, &TIM3->CH2CVR, &TIM3->CH3CVR };

    TIM_DMACmd(TIM3, TIM_DMA_CC1 | TIM_DMA_CC2 | TIM_DMA_CC3, DISABLE);
    TIM_Cmd(TIM3, DISABLE);
    for (int c = 0; c < LED_CHAINS; c++)
        DMA_Cmd(s_led_dma[c], DISABLE);

    for (int c = 0; c < LED_CHAINS; c++)
    {
        uint16_t *p = s_pwm[c];
        static const uint8_t order[3] = { 1, 0, 2 };          /* WS2812 order: G, R, B */
        for (int i = 0; i < LED_PER_CHAIN; i++)
            for (int n = 0; n < 3; n++)
            {
                int k = order[n];
                uint32_t a = (uint32_t)s_front[c][i][k] + (s_dither ? s_err[c][i][k] : 128u);
                if (s_dither) s_err[c][i][k] = (uint8_t)a;
                if ((a >> 8) > LED_MAX_LEVEL) a = LED_MAX_LEVEL << 8;
                const uint32_t *q = (const uint32_t *)s_lut[a >> 8];   /* <= LED_MAX_LEVEL (capped) */
                uint32_t *d = (uint32_t *)p;                           /* aligned: see LED_RESET */
                d[0] = q[0]; d[1] = q[1]; d[2] = q[2]; d[3] = q[3];
                p += 8;
            }
        for (int b = 0; b < 24; b++) *p++ = s_t0h;            /* dummy LED */
        /* the rest (end marker + LED_RESET slots) stays 0 = line low */
    }

    TIM_Cmd(TIM3, DISABLE);
    TIM_DMACmd(TIM3, TIM_DMA_CC1 | TIM_DMA_CC2 | TIM_DMA_CC3, DISABLE);
    TIM_SetCounter(TIM3, 0);
    for (int c = 0; c < LED_CHAINS; c++)
        *ccr[c] = s_pwm[c][0];                  /* first bit into the preload ... */
    TIM_GenerateEvent(TIM3, TIM_EventSource_Update);   /* ... and into the active register */

    for (int c = 0; c < LED_CHAINS; c++)
    {
        DMA_InitTypeDef d = {0};
        DMA_DeInit(s_led_dma[c]);
        d.DMA_PeripheralBaseAddr = (uint32_t)ccr[c];
        d.DMA_Memory0BaseAddr = (uint32_t)&s_pwm[c][1];
        d.DMA_DIR = DMA_DIR_PeripheralDST;
        d.DMA_BufferSize = LED_SLOTS - 1;
        d.DMA_PeripheralInc = DMA_PeripheralInc_Disable;
        d.DMA_MemoryInc = DMA_MemoryInc_Enable;
        d.DMA_PeripheralDataSize = DMA_PeripheralDataSize_HalfWord;
        d.DMA_MemoryDataSize = DMA_MemoryDataSize_HalfWord;
        d.DMA_Mode = DMA_Mode_Normal;
        d.DMA_Priority = DMA_Priority_VeryHigh;
        d.DMA_M2M = DMA_M2M_Disable;
        DMA_Init(s_led_dma[c], &d);
        if (c == 0) DMA_ITConfig(s_led_dma[c], DMA_IT_TC, ENABLE);   /* all three end together */
        DMA_Cmd(s_led_dma[c], ENABLE);
    }
    TIM3->INTFR = 0;                            /* drop stale compare flags */
    TIM_DMACmd(TIM3, TIM_DMA_CC1 | TIM_DMA_CC2 | TIM_DMA_CC3, ENABLE);
    TIM_Cmd(TIM3, ENABLE);
    s_frames++;
}

static void led_wait_us(uint32_t us)            /* TIM4 one-shot -> TIM4_IRQHandler */
{
    TIM_SetAutoreload(TIM4, (uint16_t)(us - 1u));
    TIM_SetCounter(TIM4, 0);
    TIM_ClearITPendingBit(TIM4, TIM_IT_Update);
    TIM_Cmd(TIM4, ENABLE);
}

void DMA2_Channel1_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void DMA2_Channel1_IRQHandler(void)
{
    DMA_ClearITPendingBit(DMA2, DMA2_IT_GL1 | DMA2_IT_TC1);
    s_phase = 1;                                  /* data out; TIM3 sends the end marker (low) */
    led_wait_us(LED_TAIL_US);
}

void TIM4_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void TIM4_IRQHandler(void)
{
    TIM_ClearITPendingBit(TIM4, TIM_IT_Update);
    if (s_phase == 1)                             /* tail over: everything off, lines idle low */
    {
        TIM_DMACmd(TIM3, TIM_DMA_CC1 | TIM_DMA_CC2 | TIM_DMA_CC3, DISABLE);
        TIM_Cmd(TIM3, DISABLE);
        for (int c = 0; c < LED_CHAINS; c++)
            DMA_Cmd(s_led_dma[c], DISABLE);
        s_phase = 2;
        led_wait_us((uint32_t)s_pause_us);
    }
    else
    {
        s_phase = 0;
        led_frame();
    }
}

void Led_SetDither(int on) { s_dither = on != 0; }
void Led_SetPause(int us) { s_pause_us = us < 100 ? 100 : us > 20000 ? 20000 : us; }

int Led_Show(void)
{
    NVIC_DisableIRQ(TIM4_IRQn);                 /* frames start there: no half old / half new */
    memcpy(s_front, s_rgb, sizeof(s_front));
    if (!s_streaming)
    {
        s_streaming = 1;
        NVIC_EnableIRQ(DMA2_Channel1_IRQn);
        led_frame();
    }
    NVIC_EnableIRQ(TIM4_IRQn);
    return 0;
}

static void hsv(int h, uint8_t v, uint8_t *r, uint8_t *g, uint8_t *b)
{
    h %= 768;
    int x = h % 256;
    if (h < 256)      { *r = (uint8_t)((255 - x) * v / 255); *g = (uint8_t)(x * v / 255); *b = 0; }
    else if (h < 512) { *r = 0; *g = (uint8_t)((255 - x) * v / 255); *b = (uint8_t)(x * v / 255); }
    else              { *r = (uint8_t)(x * v / 255); *g = 0; *b = (uint8_t)((255 - x) * v / 255); }
}

void Led_Pattern(int n)
{
    const uint8_t L = 24;           /* ~10 % - plenty for a bench test */
    switch (n)
    {
        case 1: Led_Fill(L, 0, 0); break;
        case 2: Led_Fill(0, L, 0); break;
        case 3: Led_Fill(0, 0, L); break;
        case 4: Led_Fill(L, L, L); break;
        case 5:
            for (int c = 0; c < LED_CHAINS; c++)
                for (int i = 0; i < LED_PER_CHAIN; i++)
                {
                    uint8_t r, g, b;
                    hsv((c * LED_PER_CHAIN + i) * 768 / (LED_CHAINS * LED_PER_CHAIN), L, &r, &g, &b);
                    Led_Set(c, i, r, g, b);
                }
            break;
        case 6:     /* chain A red, B green, C blue; first LED white, every 6th LED brighter */
            for (int c = 0; c < LED_CHAINS; c++)
                for (int i = 0; i < LED_PER_CHAIN; i++)
                {
                    uint8_t v = (i % 6 == 0) ? L : 3;
                    if (i == 0) Led_Set(c, i, L, L, L);
                    else Led_Set(c, i, c == 0 ? v : 0, c == 1 ? v : 0, c == 2 ? v : 0);
                }
            break;
        default: Led_Fill(0, 0, 0); break;
    }
    Led_Show();
}

/* ======================= ST7789V2 on SPI1 ======================= */
#define CS_L()  GPIO_ResetBits(GPIOA, GPIO_Pin_4)
#define CS_H()  GPIO_SetBits(GPIOA, GPIO_Pin_4)
#define DC_L()  GPIO_ResetBits(GPIOA, GPIO_Pin_6)
#define DC_H()  GPIO_SetBits(GPIOA, GPIO_Pin_6)

static void spi_wait(void)
{
    while (SPI_I2S_GetFlagStatus(SPI1, SPI_I2S_FLAG_TXE) == RESET) { }
    while (SPI_I2S_GetFlagStatus(SPI1, SPI_I2S_FLAG_BSY) != RESET) { }
}

static inline void spi_tx(uint8_t b)
{
    while (SPI_I2S_GetFlagStatus(SPI1, SPI_I2S_FLAG_TXE) == RESET) { }
    SPI_I2S_SendData(SPI1, b);
}

static void lcd_cmd(uint8_t c, const uint8_t *d, int n)
{
    CS_L();
    DC_L();
    spi_tx(c);
    spi_wait();
    DC_H();
    for (int i = 0; i < n; i++) spi_tx(d[i]);
    spi_wait();
    CS_H();
}

/* Orientation: landscape 280x240 (default, like the USB_Test UI) or portrait 240x280.
 * The panel is mounted mirrored relative to the usual ST7789 convention (portrait needed MX),
 * so portrait is 0x40 (MX). Measured: landscape 0x20 = mirrored, 0x60 = rotated 180, so landscape
 * is 0xA0 (MV|MY) and 0x60 for 180 degrees. The 40-line
 * slack of the 240x320 controller RAM lands on X in landscape (offset 20), on Y in portrait. */
static int s_w = 280, s_h = 240, s_xoff = 20, s_yoff = 0;
static uint8_t s_madctl = 0xA0;

int Lcd_Width(void)  { return s_w; }
int Lcd_Height(void) { return s_h; }

static void lcd_window(int x0, int y0, int x1, int y1)
{
    x0 += s_xoff; x1 += s_xoff;
    uint8_t ca[4] = { (uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1 };
    y0 += s_yoff; y1 += s_yoff;
    uint8_t ra[4] = { (uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1 };
    lcd_cmd(0x2A, ca, 4);
    lcd_cmd(0x2B, ra, 4);
}

/* Pixel data goes out by DMA (DMA2 ch4 via DMAMUX 12, request 63 = SPI1_TX) with the SPI in
 * 16-bit frames (MSB first = RGB565 high byte first). Commands stay 8-bit (spi_tx). */
#define LCD_DMA      DMA2_Channel4
#define LCD_DMA_MUX  DMA_MuxChannel12
#define REQ_SPI1_TX  63

static void lcd_stream(const uint16_t *src, uint32_t n, int inc)
{
    spi_wait();
    SPI_Cmd(SPI1, DISABLE);
    SPI_DataSizeConfig(SPI1, SPI_DataSize_16b);
    SPI_Cmd(SPI1, ENABLE);
    while (n)
    {
        uint32_t k = n > 65535u ? 65535u : n;
        DMA_InitTypeDef d = {0};
        DMA_DeInit(LCD_DMA);
        d.DMA_PeripheralBaseAddr = (uint32_t)&SPI1->DATAR;
        d.DMA_Memory0BaseAddr = (uint32_t)src;
        d.DMA_DIR = DMA_DIR_PeripheralDST;
        d.DMA_BufferSize = k;
        d.DMA_PeripheralInc = DMA_PeripheralInc_Disable;
        d.DMA_MemoryInc = inc ? DMA_MemoryInc_Enable : DMA_MemoryInc_Disable;
        d.DMA_PeripheralDataSize = DMA_PeripheralDataSize_HalfWord;
        d.DMA_MemoryDataSize = DMA_MemoryDataSize_HalfWord;
        d.DMA_Mode = DMA_Mode_Normal;
        d.DMA_Priority = DMA_Priority_High;
        d.DMA_M2M = DMA_M2M_Disable;
        DMA_Init(LCD_DMA, &d);
        DMA_MuxChannelConfig(LCD_DMA_MUX, REQ_SPI1_TX);
        SPI_I2S_DMACmd(SPI1, SPI_I2S_DMAReq_Tx, ENABLE);
        DMA_Cmd(LCD_DMA, ENABLE);
        while (DMA_GetCurrDataCounter(LCD_DMA)) { }
        DMA_Cmd(LCD_DMA, DISABLE);
        SPI_I2S_DMACmd(SPI1, SPI_I2S_DMAReq_Tx, DISABLE);
        if (inc) src += k;
        n -= k;
    }
    spi_wait();
    SPI_Cmd(SPI1, DISABLE);
    SPI_DataSizeConfig(SPI1, SPI_DataSize_8b);
    SPI_Cmd(SPI1, ENABLE);
}

static void lcd_ramwr(int x, int y, int w, int h)
{
    lcd_window(x, y, x + w - 1, y + h - 1);
    CS_L();
    DC_L();
    spi_tx(0x2C);
    spi_wait();
    DC_H();
}

void Lcd_Rect(int x, int y, int w, int h, uint16_t c)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > LCD_W) w = LCD_W - x;
    if (y + h > LCD_H) h = LCD_H - y;
    if (w <= 0 || h <= 0) return;
    static uint16_t color;
    color = c;
    lcd_ramwr(x, y, w, h);
    lcd_stream(&color, (uint32_t)w * (uint32_t)h, 0);
    CS_H();
}

void Lcd_Fill(uint16_t c) { Lcd_Rect(0, 0, LCD_W, LCD_H, c); }

void Lcd_Blit(int x, int y, int w, int h, const uint16_t *px)
{
    if (w <= 0 || h <= 0 || x < 0 || y < 0 || x + w > s_w || y + h > s_h) return;
    lcd_ramwr(x, y, w, h);
    lcd_stream(px, (uint32_t)w * (uint32_t)h, 1);
    CS_H();
}

void Lcd_SetOrientation(int mode)
{
    static const uint8_t mad[4] = { 0xA0, 0x60, 0x40, 0x80 };   /* landscape, landscape 180, portrait, portrait 180 */
    mode &= 3;
    s_madctl = mad[mode];
    if (mode < 2) { s_w = 280; s_h = 240; s_xoff = 20; s_yoff = 0; }
    else          { s_w = 240; s_h = 280; s_xoff = 0;  s_yoff = 20; }
    lcd_cmd(0x36, &s_madctl, 1);
}

int Lcd_Init(void)
{
    RCC_HB2PeriphClockCmd(RCC_HB2Periph_SPI1, ENABLE);
    RCC_HBPeriphClockCmd(RCC_HBPeriph_DMA2, ENABLE);
    GPIO_PinAFConfig(GPIOA, GPIO_PinSource5, GPIO_AF5);
    GPIO_PinAFConfig(GPIOA, GPIO_PinSource7, GPIO_AF5);
    GPIO_InitTypeDef g = {0};
    g.GPIO_Pin = GPIO_Pin_5 | GPIO_Pin_7;
    g.GPIO_Mode = GPIO_Mode_AF_PP;
    g.GPIO_Speed = GPIO_Speed_Very_High;
    GPIO_Init(GPIOA, &g);

    SPI_InitTypeDef s = {0};
    s.SPI_Direction = SPI_Direction_1Line_Tx;
    s.SPI_Mode = SPI_Mode_Master;
    s.SPI_DataSize = SPI_DataSize_8b;
    s.SPI_CPOL = SPI_CPOL_High;             /* ST7789 samples on rising edge: mode 3 (works with mode 0 too) */
    s.SPI_CPHA = SPI_CPHA_2Edge;
    s.SPI_NSS = SPI_NSS_Soft;
    s.SPI_BaudRatePrescaler = SPI_BaudRatePrescaler_Mode2;   /* /8 */
    s.SPI_FirstBit = SPI_FirstBit_MSB;
    s.SPI_CRCPolynomial = 7;
    SPI_Init(SPI1, &s);
    SPI_Cmd(SPI1, ENABLE);

    CS_H();
    GPIO_ResetBits(GPIOA, GPIO_Pin_3);      /* RES low */
    Delay_Ms(20);
    GPIO_SetBits(GPIOA, GPIO_Pin_3);
    Delay_Ms(120);

    static const uint8_t porch[] = { 0x0C, 0x0C, 0x00, 0x33, 0x33 };
    static const uint8_t pwr[]   = { 0xA4, 0xA1 };
    static const uint8_t gp[]    = { 0xD0, 0x04, 0x0D, 0x11, 0x13, 0x2B, 0x3F, 0x54, 0x4C, 0x18, 0x0D, 0x0B, 0x1F, 0x23 };
    static const uint8_t gn[]    = { 0xD0, 0x04, 0x0C, 0x11, 0x13, 0x2C, 0x3F, 0x44, 0x51, 0x2F, 0x1F, 0x1F, 0x20, 0x23 };
    uint8_t v;

    lcd_cmd(0x01, 0, 0);  Delay_Ms(150);    /* SWRESET */
    lcd_cmd(0x11, 0, 0);  Delay_Ms(120);    /* SLPOUT */
    lcd_cmd(0x36, &s_madctl, 1);            /* MADCTL: see Lcd_SetOrientation() (default landscape 0x60) */
    v = 0x05; lcd_cmd(0x3A, &v, 1);         /* COLMOD 16 bit */
    lcd_cmd(0xB2, porch, 5);
    v = 0x35; lcd_cmd(0xB7, &v, 1);         /* gate control */
    v = 0x19; lcd_cmd(0xBB, &v, 1);         /* VCOM */
    v = 0x2C; lcd_cmd(0xC0, &v, 1);
    v = 0x01; lcd_cmd(0xC2, &v, 1);
    v = 0x12; lcd_cmd(0xC3, &v, 1);
    v = 0x20; lcd_cmd(0xC4, &v, 1);
    v = 0x0F; lcd_cmd(0xC6, &v, 1);         /* 60 Hz */
    lcd_cmd(0xD0, pwr, 2);
    lcd_cmd(0xE0, gp, 14);
    lcd_cmd(0xE1, gn, 14);
    lcd_cmd(0x21, 0, 0);                    /* INVON (IPS panel) */
    lcd_cmd(0x13, 0, 0);                    /* NORON */
    Lcd_Fill(0x0000);
    lcd_cmd(0x29, 0, 0);                    /* DISPON */
    return 0;
}

void Lcd_TestPattern(int n)
{
    static const uint16_t bars[8] = { 0xFFFF, 0xFFE0, 0x07FF, 0x07E0, 0xF81F, 0xF800, 0x001F, 0x0000 };
    switch (n)
    {
        case 0: Lcd_Fill(0xF800); break;
        case 1: Lcd_Fill(0x07E0); break;
        case 2: Lcd_Fill(0x001F); break;
        case 3: Lcd_Fill(0xFFFF); break;
        case 5:     /* geometry: black, 4-px edges top red / bottom green / left blue / right yellow,
                       white 20x20 square in the top-left corner, grey cross through the centre */
            Lcd_Fill(0x0000);
            Lcd_Rect(0, 0, LCD_W, 4, 0xF800);
            Lcd_Rect(0, LCD_H - 4, LCD_W, 4, 0x07E0);
            Lcd_Rect(0, 4, 4, LCD_H - 8, 0x001F);
            Lcd_Rect(LCD_W - 4, 4, 4, LCD_H - 8, 0xFFE0);
            Lcd_Rect(8, 8, 20, 20, 0xFFFF);
            Lcd_Rect(LCD_W / 2 - 1, 8, 2, LCD_H - 16, 0x8410);
            Lcd_Rect(8, LCD_H / 2 - 1, LCD_W - 16, 2, 0x8410);
            break;
        default:
            for (int i = 0; i < 8; i++)
                Lcd_Rect(i * LCD_W / 8, 0, LCD_W / 8, LCD_H, bars[i]);
            Lcd_Rect(0, 0, LCD_W, 1, 0xF800);           /* 1-px red frame: all four edges visible = offsets OK */
            Lcd_Rect(0, LCD_H - 1, LCD_W, 1, 0xF800);
            Lcd_Rect(0, 0, 1, LCD_H, 0xF800);
            Lcd_Rect(LCD_W - 1, 0, 1, LCD_H, 0xF800);
            Lcd_Rect(LCD_W / 2 - 10, 20, 20, 20, 0xF800);  /* red square at the TOP: orientation */
            break;
    }
}

/* ======================= NJW1195A (3-wire, bit-banged) ======================= */
/* 16 bit MSB first: D15..D8 data, D7..D4 select address, D3..D0 chip address (ADR0/1 = GND -> 0).
 * DIFF = High (differential): select 0x0 = volume A, 0x1 = volume B, 0x4 = selector A, 0x5 = selector B.
 * Volume code: 0 = mute, 1 = +31.5 dB ... 64 = 0 dB ... 254 = -95 dB (0.5 dB steps).
 * Selector (D15..D10): 000000 mute, 010001 input 1, 011100 input 2.
 * Timing: clock >= 4 us period, setup/hold 1.6 us around the FALLING edge -> 3 us phases. CLOCK idles HIGH. */
#define NJW_LATCH GPIO_Pin_12
#define NJW_CLOCK GPIO_Pin_13
#define NJW_DATA  GPIO_Pin_15

static int s_njw_vol[2] = { 0, 0 }, s_njw_sel[2] = { 0, 0 };

void Njw_Write(uint16_t w)
{
    GPIO_SetBits(GPIOB, NJW_CLOCK);
    GPIO_ResetBits(GPIOB, NJW_LATCH);
    Delay_Us(3);
    /* The NJW1195A samples DATA on the FALLING clock edge (datasheet p.11: t5/t6 are
     * referenced to the falling edge). Change DATA while CLOCK is high, then pulse low. */
    for (int b = 15; b >= 0; b--)
    {
        if (w & (1u << b)) GPIO_SetBits(GPIOB, NJW_DATA); else GPIO_ResetBits(GPIOB, NJW_DATA);
        Delay_Us(3);                        /* t5 setup >= 1.6 us */
        GPIO_ResetBits(GPIOB, NJW_CLOCK);   /* data sampled here */
        Delay_Us(3);                        /* t6 hold >= 1.6 us, t3 low >= 2 us */
        GPIO_SetBits(GPIOB, NJW_CLOCK);
        Delay_Us(3);                        /* t2 high >= 2 us */
    }
    Delay_Us(5);                            /* t4 >= 4 us */
    GPIO_SetBits(GPIOB, NJW_LATCH);
    Delay_Us(3);
    GPIO_ResetBits(GPIOB, NJW_DATA);
}

void Njw_Volume(char ch, int v)
{
    int i = (ch == 'B' || ch == 'b') ? 1 : 0;
    int code;
    if (v > 63) v = 63;
    if (v < -190) code = 0; else code = 64 - v;      /* +63 -> 1, 0 -> 64, -190 -> 254 */
    s_njw_vol[i] = (code == 0) ? -999 : v;
    Njw_Write((uint16_t)((code << 8) | (i << 4)));
}

void Njw_Select(char ch, int sel)
{
    static const uint8_t code[3] = { 0x00, 0x44, 0x70 };   /* D15..D8 incl. D9 = 0 */
    int i = (ch == 'B' || ch == 'b') ? 1 : 0;
    if (sel < 0 || sel > 2) sel = 0;
    s_njw_sel[i] = sel;
    Njw_Write((uint16_t)((code[sel] << 8) | ((4 + i) << 4)));
}

int Njw_GetVolume(char ch) { return s_njw_vol[(ch == 'B' || ch == 'b') ? 1 : 0]; }
int Njw_GetSelect(char ch) { return s_njw_sel[(ch == 'B' || ch == 'b') ? 1 : 0]; }

void Njw_Init(void)
{
    Njw_Select('A', 1);
    Njw_Select('B', 1);
    Njw_Volume('A', 0);
    Njw_Volume('B', 0);
}
