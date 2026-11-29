#ifndef PEQ_H
#define PEQ_H
#include <stdint.h>

/* Parametric EQ settings (V3F side): two sets (0 = main / room EQ on selectable outputs,
 * 1 = headphones), 12 bands each, presets, flash storage, link to the RP (RP2350/eq.c does the
 * audio) and the web page commands. */
#define PEQ_SETS     2
#define PEQ_BANDS    12
#define PEQ_PRESETS  4               /* per set */

void Peq_Init(void);                 /* load from flash (after the settings) */
void Peq_Tick(uint32_t now_ms);      /* RP link publishing + delayed save */
int  Peq_On(int set);
void Peq_Toggle(int set);            /* device menu */
int  Peq_Active(int set);            /* preset loaded/saved and unchanged since, -1 = none */
const char *Peq_PresetName(int set, int k);   /* NULL = empty slot */
int  Peq_PresetLoad(int set, int k); /* device menu / web: 0 ok, -1 empty */

/* web page: JSON for "@eq", and the eqb / eqc / eqp commands (tok[0] = command) */
int  Peq_WebGet(char *b, int n);
int  Peq_WebCmd(int nt, char **tok); /* 0 ok, -1 unknown, -2 bad arguments */

#endif
