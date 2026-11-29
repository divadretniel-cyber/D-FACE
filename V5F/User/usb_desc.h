#ifndef USB_DESC_H
#define USB_DESC_H
#include <stdint.h>

/* Composite USB-HS device (IAD): UAC2 audio 8 out / 8 in, 48 kHz, 24 bit in 4-byte subslots
 * + CDC-ACM console. Interfaces / endpoints:
 *   IF0 AudioControl              (clock sources 1 = playback, 6 = capture, both 48 kHz fixed)
 *   IF1 AudioStreaming OUT  alt1: EP1 OUT iso async data, EP3 IN iso feedback (Q16.16, 1 ms)
 *   IF2 AudioStreaming IN   alt1: EP2 IN iso async data
 *   IF3 CDC communication         EP4 IN interrupt (unused, required)
 *   IF4 CDC data                  EP5 OUT / EP5 IN bulk 512
 * Full-speed: CDC only (audio needs high speed). */

#define USB_VID              0x1209
#define USB_PID              0xA417          /* D-FACE audio + console (pid.codes block A417-A419; bootloader = A419) */
#define USB_PID_NET          0xA418          /* D-FACE network-audio mode: console only (no Windows sound device) */

#define AUDIO_RATE           48000u          /* default; 96000 selectable by the host (SET_CUR) */
#define AUDIO_CH             8u
#define AUDIO_SUBSLOT        4u
#define AUDIO_FRAME_BYTES    (AUDIO_CH * AUDIO_SUBSLOT)          /* 32 = one TDM frame */
#define AUDIO_MAX_PKT        (16u * AUDIO_FRAME_BYTES)           /* up to 16 frames per microframe (96 kHz: 12 +- 1) */

#define IF_AC        0
#define IF_AS_OUT    1
#define IF_AS_IN     2
#define IF_CDC_COMM  3
#define IF_CDC_DATA  4

#define ID_CLOCK_PLAY   1
#define ID_IT_USB       2
#define ID_OT_SPK       3
#define ID_IT_MIC       4
#define ID_OT_USB       5
#define ID_CLOCK_CAP    6

#define CDC_PKT_HS   512u
#define CDC_PKT_FS   64u

extern const uint8_t DevDescr[18];
extern const uint8_t DevDescrNet[18];
extern uint8_t CfgDescrNetHS[];
extern const uint16_t CfgDescrNetHS_Len;
extern const uint8_t QualDescr[10];
extern uint8_t CfgDescrHS[];
extern uint8_t CfgDescrFS[];
extern const uint16_t CfgDescrHS_Len, CfgDescrFS_Len;
const uint8_t *UsbDesc_String(uint8_t idx, uint16_t *len);
void UsbDesc_Init(void);                     /* patches wTotalLength fields */

#endif
