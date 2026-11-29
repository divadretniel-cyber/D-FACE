#ifndef USBD_H
#define USBD_H
#include <stdint.h>

/* Minimal USB-HS CDC-ACM device for the bootloader (virtual COM port, no driver needed).
 * Based on WCH's EVT SimulateCDC example (USBHS, EP2 bulk OUT/IN, EP3 interrupt IN).
 * The host is request/response: one frame in, one reply out. OUT data is collected in a
 * linear buffer until the main loop consumes it with Usbd_RxDone(). */

#define USBD_VID   0x1209        /* pid.codes */
#define USBD_PID   0xA419        /* D-FACE bootloader (pid.codes block A417-A419). Until 2026-11-29: 0xB007,
                                    which pid.codes has assigned to another project - the host tools still accept it */
#define USBD_RX_SIZE  (8192 + 512)

void      Usbd_Init(void);       /* PB8/PB9 become USB (SDI debug off until the next reset) */
void      Usbd_Deinit(void);
void      Usbd_Poll(void);       /* call continuously from the main loop (no USB interrupt) */
void      Usbd_Debug(void);      /* one console line: interrupt/reset/setup counters */
int       Usbd_Configured(void);
uint32_t  Usbd_RxLen(void);
uint8_t  *Usbd_RxBuf(void);
void      Usbd_RxDone(uint32_t used);     /* drop the first 'used' bytes, re-arm reception */
int       Usbd_Tx(const uint8_t *p, uint32_t n, uint32_t timeout_ms);   /* 0 = sent */

#endif
