#ifndef SYSTIME_H
#define SYSTIME_H
/* V5F millisecond clock: TIM7 free-running at 10 kHz (16 bit, extended in software).
 * Sys_Ms() must be called at least every 6.5 s (the main loop does). */
#include <stdint.h>

void     Sys_TimeInit(void);
uint32_t Sys_Ms(void);
uint32_t Sys_Ticks(void);      /* 0.1 ms units, wraps */
static inline int Sys_Due(uint32_t now, uint32_t t) { return (int32_t)(now - t) >= 0; }

#endif
