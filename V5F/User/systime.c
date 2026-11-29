/* systime.c - V5F millisecond clock on TIM7 (see systime.h). TIM3 (WS2812) and TIM6 (millis)
 * belong to the V3F. */
#include "debug.h"
#include "systime.h"

static uint16_t s_last;
static uint32_t s_ticks, s_sub, s_ms;

void Sys_TimeInit(void)
{
    TIM_TimeBaseInitTypeDef tb = {0};
    RCC_HB1PeriphClockCmd(RCC_HB1Periph_TIM7, ENABLE);

    /* measure the timer kernel clock against the SysTick delay (like the V3F's TIM3) */
    tb.TIM_Prescaler = 99;
    tb.TIM_Period = 0xFFFF;
    tb.TIM_ClockDivision = TIM_CKD_DIV1;
    tb.TIM_CounterMode = TIM_CounterMode_Up;
    TIM_TimeBaseInit(TIM7, &tb);
    TIM_PrescalerConfig(TIM7, 99, TIM_PSCReloadMode_Immediate);
    TIM_SetCounter(TIM7, 0);
    TIM_Cmd(TIM7, ENABLE);
    Delay_Us(1000);
    uint32_t clk = (uint32_t)TIM_GetCounter(TIM7) * 100u * 1000u;
    TIM_Cmd(TIM7, DISABLE);
    /* the measurement is only ~1 % exact (Delay_Us uses HCLK / 10^6 truncated): snap it to
     * HCLK or 2 x HCLK (93.75 MHz on this board) */
    uint32_t h = HCLKClock;
    if (clk > h - h / 20u && clk < h + h / 20u) clk = h;
    else if (clk > 2u * h - h / 10u && clk < 2u * h + h / 10u) clk = 2u * h;
    else if (clk == 0) clk = h;

    tb.TIM_Prescaler = (uint16_t)(clk / 10000u - 1u);
    TIM_TimeBaseInit(TIM7, &tb);
    TIM_PrescalerConfig(TIM7, tb.TIM_Prescaler, TIM_PSCReloadMode_Immediate);
    TIM_SetCounter(TIM7, 0);
    TIM_Cmd(TIM7, ENABLE);
    s_last = 0;
}

uint32_t Sys_Ticks(void)
{
    uint16_t c = (uint16_t)TIM7->CNT;
    s_ticks += (uint16_t)(c - s_last);
    s_sub += (uint16_t)(c - s_last);
    s_last = c;
    return s_ticks;
}

uint32_t Sys_Ms(void)
{
    Sys_Ticks();
    s_ms += s_sub / 10u;
    s_sub %= 10u;
    return s_ms;
}
