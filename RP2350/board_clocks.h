#ifndef BOARD_CLOCKS_H
#define BOARD_CLOCKS_H
#include <stdbool.h>

void clocks_early_rosc(void);
bool clocks_switch_to_xosc(void);
void clocks_unreset_peripherals(void);

#endif
