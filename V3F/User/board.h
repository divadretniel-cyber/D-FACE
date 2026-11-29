/*
 * board.h - pin map and safe-state init for the final "Audio Interface BIG" board.
 * Pins as built on the board. V3F owns all of this.
 */
#ifndef __BOARD_H
#define __BOARD_H

#include "ch32h417.h"

/* RP2354 supervision */
#define RP_RUN_PORT       GPIOD
#define RP_RUN_PIN        GPIO_Pin_2    /* PD2, R269 10k pull-down: low = reset */
#define RP_BOOTSEL_PORT   GPIOE
#define RP_BOOTSEL_PIN    GPIO_Pin_4    /* PE4, open-drain, low at reset = BOOTSEL */
#define RP_IRQ_PORT       GPIOE
#define RP_IRQ_PIN        GPIO_Pin_5    /* PE5, RP GPIO27 -> MCU */
#define RP_SWCLK_PORT     GPIOD
#define RP_SWCLK_PIN      GPIO_Pin_0    /* PD0 */
#define RP_SWDIO_PORT     GPIOD
#define RP_SWDIO_PIN      GPIO_Pin_1    /* PD1 */

/* Latching relays (AP1511B FBC: rising edge = set pulse, falling = reset pulse) */
#define RELAY_COUNT       6   /* 0..3 = SW_OUT1..4, 4 = PAD_1, 5 = PAD_2 */

/* Phantom gates (also OR-ed into the 40 V boost enable) */
#define PHANTOM1_PORT     GPIOF
#define PHANTOM1_PIN      GPIO_Pin_13   /* PF13 */
#define PHANTOM2_PORT     GPIOB
#define PHANTOM2_PIN      GPIO_Pin_2    /* PB2 - never SAI */

/* Ethernet LEDs, cathode on the pin (anode to DVDD1 via 1k): active low */
#define LED_ETH_PORT      GPIOF
#define LED_GREEN_PIN     GPIO_Pin_0    /* PF0 */
#define LED_YELLOW_PIN    GPIO_Pin_2    /* PF2 */

/* Inputs */
#define POE_DET_PORT      GPIOF
#define POE_DET_PIN       GPIO_Pin_6    /* PF6, ~3.1 V when the PoE flyback runs */
#define ENC_PORT          GPIOE
#define ENC_A_PIN         GPIO_Pin_13
#define ENC_B_PIN         GPIO_Pin_14
#define ENC_SW_PIN        GPIO_Pin_15

typedef enum { CC_NONE = 0, CC_DEFAULT, CC_1A5, CC_3A0 } cc_level_t;

void        Board_VIO18Report(void);
void        Board_SafeInit(void);
void        Board_RP_Run(int run);
int         Board_RP_IsRunning(void);
void        Board_RP_Bootsel(int hold_low);
void        Board_RelayToggle(int idx);       /* one edge = one coil pulse */
int         Board_RelayLevel(int idx);
void        Board_RelaySet(int idx, int level);  /* forced state (1-2 pulses, 25 ms each) */
#define     RELAY_PAD1   4                   /* indices of the input pad relays */
#define     RELAY_PAD2   5
#define     PAD_ON_LEVEL 0                   /* FBC level for "pad engaged" (verified: 1 was reversed) */
const char *Board_RelayName(int idx);
void        Board_Phantom(int ch, int on);    /* ch 1/2 */
int         Board_PhantomState(int ch);
void        Board_LedGreen(int on);
void        Board_LedYellow(int on);
int         Board_PoE(void);
cc_level_t  Board_ReadCC(int port);           /* port 1 = CC1 PB3, 2 = CC2 PB4 */
const char *Board_CCName(cc_level_t l);
uint8_t     Board_EncoderRaw(void);           /* bit0 A, bit1 B, bit2 SW (1 = released) */

void        RPLink_Init(uint32_t baud);       /* USART5: PE2 RX (AF4), PE3 TX (AF11) */
int         RPLink_GetChar(void);             /* -1 if none */
void        RPLink_PutChar(uint8_t c);            /* queued, sent by the TXE interrupt */
void        Board_MillisInit(uint32_t timer_clk_hz); /* TIM6 as a real millisecond clock */
uint32_t    Board_Millis(void);

#endif
