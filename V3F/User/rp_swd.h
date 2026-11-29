/*
 * rp_swd.h - bit-banged SWD from the CH32H417 (PD0 SWCLK, PD1 SWDIO) to the
 * RP2354 (ADIv6 DP, core 0 MEM-AP at 0x2000), plus a flash programmer that
 * runs a small RAM stub on the RP (RP2350/flash_stub).
 */
#ifndef __RP_SWD_H
#define __RP_SWD_H

#include <stdint.h>

#define SWD_OK          0
#define SWD_ERR_ACK    -1
#define SWD_ERR_PARITY -2
#define SWD_ERR_ID     -3
#define SWD_ERR_TIMEOUT -4
#define SWD_ERR_STUB   -5

int  RPSWD_Connect(uint32_t *dpidr);          /* line reset / dormant wake, power-up */
int  RPSWD_HaltCore0(void);
int  RPSWD_ResetHaltCore0(void);              /* VC_CORERESET + SYSRESETREQ */
int  RPSWD_MemRead(uint32_t addr, uint32_t *val);
int  RPSWD_MemWrite(uint32_t addr, uint32_t val);
int  RPSWD_MemWriteBlock(uint32_t addr, const uint32_t *src, uint32_t words);
int  RPSWD_ReadCoreReg(uint32_t sel, uint32_t *val);   /* core must be halted */
int  RPSWD_ResumeCore0(void);
void RPSWD_BootselReset(void);
int  RPSWD_RunToBreakpoint(uint32_t addr, uint32_t timeout_ms, uint32_t *pc_out);

/* Flash programming through the RAM stub */
int  RPFlash_Begin(void);                     /* connect, reset-halt, load + start stub */
int  RPFlash_Erase(uint32_t offs, uint32_t len);
int  RPFlash_Program(uint32_t offs, const uint8_t *data, uint32_t len);  /* len % 256 == 0, <= 4096 */
int  RPFlash_Crc(uint32_t offs, uint32_t len, uint32_t *crc);
void RPFlash_End(void);                       /* SWD lines released, RP reset via RUN pin */

uint32_t Crc32_Update(uint32_t crc, const uint8_t *p, uint32_t n);   /* crc starts at 0 */

#endif
