#ifndef FX_H
#define FX_H
#include <stdint.h>

/* Input effects of the direct monitor (V3F side): settings per input (low cut, 4 EQ bands,
 * compressor), flash storage, link to the RP (RP2350/fx.c does the audio) and the web commands.
 * The display only has the master switch (Inputs -> Effects). */
#define FX_INS    2
#define FX_BANDS  4

void Fx_Init(void);                  /* load from flash */
void Fx_Tick(uint32_t now_ms);       /* RP link publishing + delayed save */
int  Fx_On(void);                    /* master switch */
void Fx_Toggle(void);
int  Fx_ActiveInputs(void);          /* inputs processed now: each takes one channel off the EQ limit */
int  Fx_Gr(int in);                  /* gain reduction now, 0.1 dB */

/* web page: JSON for "@fx", and the fxs / fxb commands (tok[0] = command) */
int  Fx_WebGet(char *b, int n);
int  Fx_WebCmd(int nt, char **tok);  /* 0 ok, -1 unknown, -2 bad arguments */

#endif
