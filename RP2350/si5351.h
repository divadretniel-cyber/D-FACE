#ifndef SI5351_H
#define SI5351_H
#include <stdint.h>
#include "hardware/i2c.h"

/* Program CLK0 = 12.288 MHz. Returns 0 on success, <0 on failure. */
int si5351_start_12288(i2c_inst_t *i2c, uint8_t *status_out);
int si5351_read(uint8_t reg, uint8_t *val);
int si5351_set_plla_num(uint32_t b);     /* media clock steering, see si5351.c */

#endif
