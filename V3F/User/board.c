/*
 * board.c - safe-state pin init and low-level helpers for the final
 * "Audio Interface BIG" board (pin map in board.h).
 *
 * Board_SafeInit() puts every actuator into a defined, harmless state:
 *   - RP2354 held in reset (PD2 low), BOOTSEL released (PE4 open-drain high)
 *   - phantom gates off, relay FBC lines low (no edge = no coil pulse)
 *   - WS2812 data lines low (floating DI lines can light random LEDs)
 *   - display held in reset, NJW1195 CLOCK idle high
 *   - I2C PB10/PB11 Hi-Z (the RP owns the codec I2C)
 */
#include "debug.h"
#include "board.h"
#include "ch32h417_usbpd.h"

typedef struct { GPIO_TypeDef *port; uint16_t pin; const char *name; } pin_t;

static const pin_t s_relay[RELAY_COUNT] = {
    { GPIOD, GPIO_Pin_7,  "SW_OUT1 (XLR1 Line/AES)" },
    { GPIOF, GPIO_Pin_3,  "SW_OUT2 (XLR2 Line/AES)" },
    { GPIOF, GPIO_Pin_4,  "SW_OUT3 (XLR3 Line/AES)" },
    { GPIOF, GPIO_Pin_5,  "SW_OUT4 (XLR4 Line/AES)" },
    { GPIOF, GPIO_Pin_12, "PAD_1 (input 1 pad, K11)" },
    { GPIOF, GPIO_Pin_11, "PAD_2 (input 2 pad, K10)" },
};
static uint8_t s_relayLevel[RELAY_COUNT];
static uint8_t s_phantom[2];

static void pin_cfg(GPIO_TypeDef *port, uint16_t pins, GPIOMode_TypeDef mode)
{
    GPIO_InitTypeDef g = {0};
    g.GPIO_Pin   = pins;
    g.GPIO_Mode  = mode;
    g.GPIO_Speed = GPIO_Speed_Low;
    GPIO_Init(port, &g);
}

void Board_VIO18Report(void)
{
    uint32_t ctlr = PWR->CTLR;
    printf(" VIO18        : PWR_CTLR=0x%08lX SWCR=%u VSEL=%lu (want 1/7) init-status=%u\r\n",
           (unsigned long)ctlr,
           (ctlr & PWR_CTLR_VIO_SWCR) ? 1u : 0u,
           (unsigned long)((ctlr & PWR_CTLR_VSEL_VIO18) >> 10),
           (unsigned)PWR_GetVIO18InitialStatus());
}

void Board_SafeInit(void)
{
    RCC_HB2PeriphClockCmd(RCC_HB2Periph_AFIO | RCC_HB2Periph_GPIOA | RCC_HB2Periph_GPIOB |
                          RCC_HB2Periph_GPIOC | RCC_HB2Periph_GPIOD | RCC_HB2Periph_GPIOE |
                          RCC_HB2Periph_GPIOF, ENABLE);

    /* RP2354: reset asserted first, then BOOTSEL released (open-drain high = Hi-Z) */
    GPIO_ResetBits(RP_RUN_PORT, RP_RUN_PIN);
    pin_cfg(RP_RUN_PORT, RP_RUN_PIN, GPIO_Mode_Out_PP);
    GPIO_SetBits(RP_BOOTSEL_PORT, RP_BOOTSEL_PIN);
    pin_cfg(RP_BOOTSEL_PORT, RP_BOOTSEL_PIN, GPIO_Mode_Out_OD);
    pin_cfg(RP_IRQ_PORT, RP_IRQ_PIN, GPIO_Mode_IPD);
    pin_cfg(GPIOD, RP_SWCLK_PIN | RP_SWDIO_PIN, GPIO_Mode_IN_FLOATING);

    /* Phantom off */
    GPIO_ResetBits(PHANTOM1_PORT, PHANTOM1_PIN);
    pin_cfg(PHANTOM1_PORT, PHANTOM1_PIN, GPIO_Mode_Out_PP);
    GPIO_ResetBits(PHANTOM2_PORT, PHANTOM2_PIN);
    pin_cfg(PHANTOM2_PORT, PHANTOM2_PIN, GPIO_Mode_Out_PP);

    /* Relay FBC lines low (already pulled low by 200k: no edge, no pulse) */
    for (int i = 0; i < RELAY_COUNT; i++)
    {
        GPIO_ResetBits(s_relay[i].port, s_relay[i].pin);
        pin_cfg(s_relay[i].port, s_relay[i].pin, GPIO_Mode_Out_PP);
        s_relayLevel[i] = 0;
    }

    /* WS2812 chains PC6/PC7/PC8 low */
    GPIO_ResetBits(GPIOC, GPIO_Pin_6 | GPIO_Pin_7 | GPIO_Pin_8);
    pin_cfg(GPIOC, GPIO_Pin_6 | GPIO_Pin_7 | GPIO_Pin_8, GPIO_Mode_Out_PP);

    /* Display: RES (PA3) low, CS (PA4) high, SCK/MOSI/DC low */
    GPIO_ResetBits(GPIOA, GPIO_Pin_3 | GPIO_Pin_5 | GPIO_Pin_6 | GPIO_Pin_7);
    GPIO_SetBits(GPIOA, GPIO_Pin_4);
    pin_cfg(GPIOA, GPIO_Pin_3 | GPIO_Pin_4 | GPIO_Pin_5 | GPIO_Pin_6 | GPIO_Pin_7, GPIO_Mode_Out_PP);

    /* NJW1195A: CLOCK (PB13) idles high, DATA (PB15) low, LATCH (PB12) high */
    GPIO_SetBits(GPIOB, GPIO_Pin_13 | GPIO_Pin_12);
    GPIO_ResetBits(GPIOB, GPIO_Pin_15);
    pin_cfg(GPIOB, GPIO_Pin_12 | GPIO_Pin_13 | GPIO_Pin_15, GPIO_Mode_Out_PP);

    /* I2C owned by the RP: keep Hi-Z */
    pin_cfg(GPIOB, GPIO_Pin_10 | GPIO_Pin_11, GPIO_Mode_IN_FLOATING);

    /* ETH LEDs as GPIO, off (active low) */
    GPIO_SetBits(LED_ETH_PORT, LED_GREEN_PIN | LED_YELLOW_PIN);
    pin_cfg(LED_ETH_PORT, LED_GREEN_PIN | LED_YELLOW_PIN, GPIO_Mode_Out_PP);

    /* Inputs: PoE detect, encoder (external 10k pull-ups), CC1/CC2 (5.1k Rd on board) */
    pin_cfg(POE_DET_PORT, POE_DET_PIN, GPIO_Mode_IN_FLOATING);
    pin_cfg(ENC_PORT, ENC_A_PIN | ENC_B_PIN | ENC_SW_PIN, GPIO_Mode_IN_FLOATING);
    pin_cfg(GPIOB, GPIO_Pin_3 | GPIO_Pin_4, GPIO_Mode_IN_FLOATING);
}

/* ---------- RP2354 ---------- */

void Board_RP_Run(int run)
{
    if (run) GPIO_SetBits(RP_RUN_PORT, RP_RUN_PIN);
    else     GPIO_ResetBits(RP_RUN_PORT, RP_RUN_PIN);
}

int Board_RP_IsRunning(void)
{
    return GPIO_ReadOutputDataBit(RP_RUN_PORT, RP_RUN_PIN) ? 1 : 0;
}

void Board_RP_Bootsel(int hold_low)
{
    if (hold_low) GPIO_ResetBits(RP_BOOTSEL_PORT, RP_BOOTSEL_PIN);
    else          GPIO_SetBits(RP_BOOTSEL_PORT, RP_BOOTSEL_PIN);
}

/* ---------- relays / phantom ---------- */

void Board_RelayToggle(int idx)
{
    if (idx < 0 || idx >= RELAY_COUNT) return;
    s_relayLevel[idx] ^= 1;
    if (s_relayLevel[idx]) GPIO_SetBits(s_relay[idx].port, s_relay[idx].pin);
    else                   GPIO_ResetBits(s_relay[idx].port, s_relay[idx].pin);
    Delay_Ms(25);   /* AP1511B one-shot ~20 ms: keep edges on one FBC >= 20 ms apart */
}

/* Drive a latching relay into the state of FBC level 'level' (1 = rising edge = OUT1 pulse,
 * 0 = falling edge = OUT2 pulse). The coil state cannot be read back, so the last edge must
 * be the wanted one: if the pin is already at that level, go the other way first (2 pulses). */
void Board_RelaySet(int idx, int level)
{
    if (idx < 0 || idx >= RELAY_COUNT) return;
    level = level ? 1 : 0;
    if (s_relayLevel[idx] == level) Board_RelayToggle(idx);
    Board_RelayToggle(idx);
}

int Board_RelayLevel(int idx)
{
    return (idx >= 0 && idx < RELAY_COUNT) ? s_relayLevel[idx] : 0;
}

const char *Board_RelayName(int idx)
{
    return (idx >= 0 && idx < RELAY_COUNT) ? s_relay[idx].name : "?";
}

void Board_Phantom(int ch, int on)
{
    if (ch == 1)
    {
        if (on) GPIO_SetBits(PHANTOM1_PORT, PHANTOM1_PIN); else GPIO_ResetBits(PHANTOM1_PORT, PHANTOM1_PIN);
        s_phantom[0] = on ? 1 : 0;
    }
    else if (ch == 2)
    {
        if (on) GPIO_SetBits(PHANTOM2_PORT, PHANTOM2_PIN); else GPIO_ResetBits(PHANTOM2_PORT, PHANTOM2_PIN);
        s_phantom[1] = on ? 1 : 0;
    }
}

int Board_PhantomState(int ch)
{
    return (ch == 1 || ch == 2) ? s_phantom[ch - 1] : 0;
}

/* ---------- LEDs / inputs ---------- */

void Board_LedGreen(int on)  { GPIO_WriteBit(LED_ETH_PORT, LED_GREEN_PIN,  on ? Bit_RESET : Bit_SET); }
void Board_LedYellow(int on) { GPIO_WriteBit(LED_ETH_PORT, LED_YELLOW_PIN, on ? Bit_RESET : Bit_SET); }

int Board_PoE(void)
{
    return GPIO_ReadInputDataBit(POE_DET_PORT, POE_DET_PIN) ? 1 : 0;
}

uint8_t Board_EncoderRaw(void)
{
    uint16_t v = GPIO_ReadInputData(ENC_PORT);
    return (uint8_t)(((v & ENC_A_PIN) ? 1 : 0) | ((v & ENC_B_PIN) ? 2 : 0) | ((v & ENC_SW_PIN) ? 4 : 0));
}

/* CC1/CC2 via the USBPD comparator. The board has the 5.1k Rd to GND, so the
 * internal pull-down/pull-up stay off. Rp advertisement seen across Rd:
 *   default USB 0.25-0.61 V, 1.5 A 0.70-1.16 V, 3.0 A 1.31-2.04 V
 * thresholds used: 0.22 V attached, 0.66 V >= 1.5 A, 1.23 V = 3.0 A. */
static int cc_above(volatile uint16_t *reg, uint16_t cmp)
{
    *reg = (uint16_t)((*reg & ~(CC_CMP_Mask | CC_PD | CC_PU_Mask)) | cmp);
    Delay_Us(5);
    return (*reg & PA_CC_AI) ? 1 : 0;
}

cc_level_t Board_ReadCC(int port)
{
    volatile uint16_t *reg;
    cc_level_t l = CC_NONE;

    RCC_HBPeriphClockCmd(RCC_HBPeriph_USBPD, ENABLE);
    reg = (port == 1) ? &USBPD->PORT_CC1 : &USBPD->PORT_CC2;

    if (cc_above(reg, CC_CMP_22))
    {
        l = CC_DEFAULT;
        if (cc_above(reg, CC_CMP_66))  l = CC_1A5;
        if (cc_above(reg, CC_CMP_123)) l = CC_3A0;
    }
    *reg &= ~CC_CMP_Mask;
    return l;
}

const char *Board_CCName(cc_level_t l)
{
    switch (l)
    {
        case CC_DEFAULT: return "attached, default USB (0.5/0.9 A)";
        case CC_1A5:     return "attached, 1.5 A";
        case CC_3A0:     return "attached, 3.0 A";
        default:         return "open";
    }
}

/* ---------- RP control UART (USART5) ---------- */

void RPLink_Init(uint32_t baud)
{
    GPIO_InitTypeDef  g = {0};
    USART_InitTypeDef u = {0};

    RCC_HB1PeriphClockCmd(RCC_HB1Periph_USART5, ENABLE);
    RCC_HB2PeriphClockCmd(RCC_HB2Periph_AFIO | RCC_HB2Periph_GPIOE, ENABLE);

    GPIO_PinAFConfig(GPIOE, GPIO_PinSource2, GPIO_AF4);    /* PE2 USART5_RX */
    GPIO_PinAFConfig(GPIOE, GPIO_PinSource3, GPIO_AF11);   /* PE3 USART5_TX */

    g.GPIO_Pin   = GPIO_Pin_2;
    g.GPIO_Mode  = GPIO_Mode_IPU;      /* RP GPIO28 is Hi-Z until its firmware runs */
    g.GPIO_Speed = GPIO_Speed_High;
    GPIO_Init(GPIOE, &g);

    g.GPIO_Pin  = GPIO_Pin_3;
    g.GPIO_Mode = GPIO_Mode_AF_PP;
    GPIO_Init(GPIOE, &g);

    u.USART_BaudRate            = baud;
    u.USART_WordLength          = USART_WordLength_8b;
    u.USART_StopBits            = USART_StopBits_1;
    u.USART_Parity              = USART_Parity_No;
    u.USART_HardwareFlowControl = USART_HardwareFlowControl_None;
    u.USART_Mode                = USART_Mode_Tx | USART_Mode_Rx;
    USART_Init(USART5, &u);
    USART_Cmd(USART5, ENABLE);
    USART_ITConfig(USART5, USART_IT_RXNE, ENABLE);
    NVIC_EnableIRQ(USART5_IRQn);
}

/* RX through the RXNE interrupt into a ring buffer (polling from the 1 ms
 * main loop overran the 1-byte RX register). */
#define RP_RX_SIZE 4096u
static volatile uint8_t  s_rpRx[RP_RX_SIZE];
static volatile uint32_t s_rpHead, s_rpTail;

/* TX through a ring and the TXE interrupt: senders (UI publishing, V5F requests) never block
 * for the ~87 us per character any more. */
#define RP_TX_SIZE 512u
static volatile uint8_t  s_rpTx[RP_TX_SIZE];
static volatile uint32_t s_rpTxHead, s_rpTxTail;

void USART5_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void USART5_IRQHandler(void)
{
    while (USART_GetFlagStatus(USART5, USART_FLAG_RXNE) != RESET ||
           USART_GetFlagStatus(USART5, USART_FLAG_ORE) != RESET)
    {
        uint8_t c = (uint8_t)USART_ReceiveData(USART5);
        uint32_t h = s_rpHead, n = (h + 1u) % RP_RX_SIZE;
        if (n != s_rpTail) { s_rpRx[h] = c; s_rpHead = n; }
    }
    if ((USART5->CTLR1 & USART_CTLR1_TXEIE) && USART_GetFlagStatus(USART5, USART_FLAG_TXE) != RESET)
    {
        uint32_t t = s_rpTxTail;
        if (t == s_rpTxHead) USART_ITConfig(USART5, USART_IT_TXE, DISABLE);   /* ring empty */
        else { USART_SendData(USART5, s_rpTx[t]); s_rpTxTail = (t + 1u) % RP_TX_SIZE; }
    }
}

int RPLink_GetChar(void)
{
    uint32_t t = s_rpTail;
    if (t == s_rpHead) return -1;
    int c = s_rpRx[t];
    s_rpTail = (t + 1u) % RP_RX_SIZE;
    return c;
}

void RPLink_PutChar(uint8_t c)
{
    uint32_t h = s_rpTxHead, n = (h + 1u) % RP_TX_SIZE;
    while (n == s_rpTxTail) { }                  /* ring full: wait for the interrupt */
    s_rpTx[h] = c;
    s_rpTxHead = n;
    USART_ITConfig(USART5, USART_IT_TXE, ENABLE);
}


/* ---------- millisecond time base (TIM6, 10 kHz free-running, accumulated in software) ---------- */
static uint16_t s_tim6_last;
static uint32_t s_tick_sub, s_millis;

void Board_MillisInit(uint32_t timer_clk_hz)
{
    TIM_TimeBaseInitTypeDef tb = {0};
    RCC_HB1PeriphClockCmd(RCC_HB1Periph_TIM6, ENABLE);
    tb.TIM_Prescaler = (uint16_t)(timer_clk_hz / 10000u - 1u);
    tb.TIM_Period = 0xFFFF;
    tb.TIM_ClockDivision = TIM_CKD_DIV1;
    tb.TIM_CounterMode = TIM_CounterMode_Up;
    TIM_TimeBaseInit(TIM6, &tb);
    TIM_Cmd(TIM6, ENABLE);
    s_tim6_last = (uint16_t)TIM6->CNT;
}

/* Must be called at least every 6.5 s (16-bit counter at 10 kHz); the main loop does. */
uint32_t Board_Millis(void)
{
    uint16_t c = (uint16_t)TIM6->CNT;
    s_tick_sub += (uint16_t)(c - s_tim6_last);
    s_tim6_last = c;
    s_millis += s_tick_sub / 10u;
    s_tick_sub %= 10u;
    return s_millis;
}
