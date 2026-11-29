#ifndef ETH_H
#define ETH_H
/*
 * eth.h - Ethernet MAC + integrated 10/100 PHY of the CH32H417, polled, with the IEEE 1588
 * hardware clock (V5F). Written from scratch; the PHY link handling follows WCH's MAC_RAW example.
 *
 * Enhanced (32-byte) DMA descriptors: with the PTP block enabled the MAC writes RX/TX
 * timestamps into descriptor words 6/7 (RM 31.5.2/31.5.3: "When IEEE 1588 functionality is
 * enabled, enhanced descriptors must be used"). The 2026-09 dev-board driver used standard
 * descriptors, so the timestamps overwrote the buffer/next pointers and
 * corrupted the descriptor rings.
 *
 * PTP clock: 32-bit seconds + 31-bit binary sub-seconds (1 LSB = 2^-31 s), fine update mode
 * (addend register) for frequency, TSSTU for phase steps.
 */
#include <stdint.h>

#define ETH_FRAME_MAX  1536

typedef struct { uint32_t sec, ns; } eth_ts_t;

void Eth_Init(const uint8_t mac[6]);
void Eth_GetMac(uint8_t mac[6]);       /* factory MAC (ROM) */
void Eth_Poll(void);                   /* link state machine, RX frames -> Net_Rx, TX timestamps */
int  Eth_LinkUp(void);                 /* 0 = down, 10 / 100 = up at that speed */

/* TX: get a free frame buffer, fill it, send it. tag != 0 asks for a hardware TX timestamp,
 * delivered later through Net_TxTimestamp(tag, ts). Eth_TxBuf returns 0 if the ring is full. */
uint8_t *Eth_TxBuf(void);
void     Eth_TxSend(uint16_t len, uint32_t tag);

/* called by Eth_Poll (implemented in net.c) */
void Net_Rx(uint8_t *frame, uint32_t len, const eth_ts_t *ts);
void Net_TxTimestamp(uint32_t tag, const eth_ts_t *ts);

/* PTP hardware clock */
void Eth_PtpNow(eth_ts_t *t);
void Eth_PtpSet(uint32_t sec, uint32_t ns);
void Eth_PtpStep(int64_t delta_ns);    /* add delta (may be negative) */
void Eth_PtpAdjFreq(int32_t ppb);      /* frequency offset relative to nominal, parts per 10^9 */
int32_t Eth_PtpFreq(void);             /* current setting */

/* statistics */
typedef struct
{
    uint32_t rx_frames, rx_errors, rx_bytes, tx_frames, tx_full, tx_ts, rbu, link_changes;
} eth_stats_t;
extern eth_stats_t g_eth_stats;
void Eth_PrintStatus(void);
void Eth_PhyCmd(int mode);           /* console Ex<n>: PHY diagnostics, see eth.c */
void Eth_SetPara(uint32_t v);        /* console Eq<hex>: undocumented PHY analog value (WCH 0xC2000) */

#endif
