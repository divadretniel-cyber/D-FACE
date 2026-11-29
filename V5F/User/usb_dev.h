#ifndef USB_DEV_H
#define USB_DEV_H
#include <stdint.h>

/* USB-HS composite device on the V5F core: UAC2 audio (8x8, 48 kHz) streaming directly
 * between USB and the TDM DMA rings (tdm_link.c), plus a CDC console bridged to the V3F
 * through the shared SRAM (ipc_shared.h). Interrupt driven (USBHS IRQ on this core). */

void Usb_Init(void);
void Usb_Poll(void);
void Usb_SetNetMode(int on);           /* 1: re-enumerate as console only (1209:A418), 0: audio + console */
int  Usb_NetMode(void);
uint32_t Usb_RequestedRate(void);   /* sample rate the host set (48000 / 96000) */
void Usb_SetRate(uint32_t rate);     /* apply it to the USB side (feedback, packet sizes) */          /* main loop: console pump, status to SHM */

#endif
