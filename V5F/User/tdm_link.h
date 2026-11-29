#ifndef TDM_LINK_H
#define TDM_LINK_H
#include <stdint.h>

/* TDM8 link V5F <-> RP2354, frames of 8 x 32-bit slots at the sample rate (48 or 96 kHz), both directions DMA driven:
 *   MCU -> RP: SAI Block B async slave TX (PA14 BCK, PA15 FS in, PA13 data out), DMA1 ch1,
 *              circular over a TX ring of TDM_FRAMES frames.
 *   RP -> MCU: SPI4 slave 1-line RX, 16-bit (PE2 SCK, PE5 data), DMA1 ch2, circular over an
 *              RX ring of TDM_FRAMES frames (2 half-words per slot).
 * Start-up handshake with the RP over its control UART (USART5 TX, PE3): 'S' = RP switches
 * GPIO27/28 to PIO, 'G' = RP starts the SPI clock at the next frame boundary, so ring word 0
 * is slot 0. Link test (console 'l'): both directions carry a known pattern in every slot, audio muted. */

#define TDM_SLOTS   8
#define TDM_FRAMES  128                      /* ring length: 2.67 ms at 48 kHz */

int  TdmLink_Start(void);                    /* 0 = running */

/* Ring access for the USB audio path (frames of TDM_SLOTS words; a slot word is a 24-bit
 * sample left-aligned in 32 bits = the USB 4-byte subslot value):
 *   TX ring: the SAI DMA is currently reading frame TdmLink_TxReadFrame(); write ahead of it.
 *   RX ring: frames before TdmLink_RxWriteFrame() are complete (2 half-words per slot, high first). */
uint32_t       *TdmLink_TxRing(void);
uint32_t        TdmLink_TxReadFrame(void);
const uint16_t *TdmLink_RxRing(void);
uint32_t        TdmLink_RxWriteFrame(void);
void TdmLink_Poll(void);
void TdmLink_TestFill(int on);
void TdmLink_Stop(void);
void TdmLink_SetRate(uint32_t rate);         /* 48000 / 96000: stop, RP 'F', restart */               /* link test pattern in the TX ring (1) or silence (0) */                     /* call often: checks new RX frames, updates IPC */

uint32_t TdmLink_Epoch(void);               /* +1 per link start */
uint32_t TdmLink_RxPosHw(void);             /* RX DMA: half-words written, mod ring */
uint32_t TdmLink_TxPosW(void);              /* TX DMA: words read, mod ring */

#endif
