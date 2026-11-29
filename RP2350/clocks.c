/*
 * clocks.c - RP2354 clock setup (Si5351 12.288 MHz on XIN -> 294.912 MHz clk_sys).
 *
 * XIN is driven by Si5351 CLK0, which is OFF after power-up. So:
 *   1. clocks_early_rosc(): run everything from the ring oscillator, start the
 *      timer ticks (rough), take I2C0 / IO out of reset.
 *   2. (caller programs the Si5351 -> 12.288 MHz on XIN)
 *   3. clocks_switch_to_xosc(): XOSC with the external clock, clk_ref = XOSC,
 *      PLL_SYS 12.288 x 120 = 1474.56 MHz / 5 / 1 = 294.912 MHz = clk_sys (overclocked 2x;
 *      runs reliably at ~300 MHz on the fixed 1.15 V core supply), clk_peri = clk_sys / 2 = 147.456 MHz.
 *      XIP flash: QMI CLKDIV 6 / RXDELAY 4 = the same 49 MHz SCK and sample delay as before.
 */
#include "pico/stdlib.h"
#include "hardware/clocks.h"
#include "hardware/pll.h"
#include "hardware/xosc.h"
#include "hardware/resets.h"
#include "hardware/ticks.h"
#include "hardware/structs/xosc.h"
#include "hardware/structs/qmi.h"
#include "board_clocks.h"

#define ROSC_NOMINAL_HZ  11000000u   /* only used for rough delays / I2C divider */

static void start_ticks(uint32_t ref_mhz)
{
    tick_start(TICK_TIMER0, ref_mhz);
    tick_start(TICK_TIMER1, ref_mhz);
    tick_start(TICK_WATCHDOG, ref_mhz);
}

void clocks_early_rosc(void)
{
    /* The bootrom leaves clk_sys on its AUX input (auxsrc = ROSC). The SDK helper
     * rewrites AUXSRC before leaving AUX, which would briefly select PLL_SYS (dead,
     * in reset) and stop clk_sys for good. So first move clk_sys to clk_ref by hand. */
    hw_clear_bits(&clocks_hw->clk[clk_sys].ctrl, CLOCKS_CLK_SYS_CTRL_SRC_BITS);
    while (!(clocks_hw->clk[clk_sys].selected & 1u))
        tight_loop_contents();

    /* clk_sys -> clk_ref (glitchless), clk_ref -> ROSC */
    clock_configure_undivided(clk_sys, CLOCKS_CLK_SYS_CTRL_SRC_VALUE_CLK_REF, 0, ROSC_NOMINAL_HZ);
    clock_configure_undivided(clk_ref, CLOCKS_CLK_REF_CTRL_SRC_VALUE_ROSC_CLKSRC_PH, 0, ROSC_NOMINAL_HZ);
    clock_configure_undivided(clk_peri, 0, CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLK_SYS, ROSC_NOMINAL_HZ);

    unreset_block_mask_wait_blocking(RESETS_RESET_IO_BANK0_BITS | RESETS_RESET_PADS_BANK0_BITS |
                                     RESETS_RESET_I2C0_BITS | RESETS_RESET_TIMER0_BITS |
                                     RESETS_RESET_TIMER1_BITS);
    start_ticks(ROSC_NOMINAL_HZ / MHZ);
}


/* XIP flash timing for clk_sys 294.912 MHz: CLKDIV 3 -> 6 (49 MHz SCK), RXDELAY 2 -> 4 (same
 * delay in ns). Runs from RAM because it changes the timing of the flash it would execute from. */
static void __no_inline_not_in_flash_func(qmi_slow_down)(void)
{
    uint32_t t = qmi_hw->m[0].timing;
    t = (t & ~(QMI_M0_TIMING_CLKDIV_BITS | QMI_M0_TIMING_RXDELAY_BITS)) |
        (6u << QMI_M0_TIMING_CLKDIV_LSB) | (4u << QMI_M0_TIMING_RXDELAY_LSB);
    qmi_hw->m[0].timing = t;
    __asm volatile("dsb");
}

bool clocks_switch_to_xosc(void)
{
    /* XOSC with a timeout (the SDK xosc_init() waits forever) */
    xosc_hw->ctrl = XOSC_CTRL_FREQ_RANGE_VALUE_1_15MHZ;
    xosc_hw->startup = ((XOSC_HZ / 1000u + 128u) / 256u) * PICO_XOSC_STARTUP_DELAY_MULTIPLIER;
    hw_set_bits(&xosc_hw->ctrl, XOSC_CTRL_ENABLE_VALUE_ENABLE << XOSC_CTRL_ENABLE_LSB);
    for (uint32_t i = 0; !(xosc_hw->status & XOSC_STATUS_STABLE_BITS); i++)
    {
        if (i > 2000000u) return false;
    }

    clock_configure_undivided(clk_ref, CLOCKS_CLK_REF_CTRL_SRC_VALUE_XOSC_CLKSRC, 0, XOSC_HZ);
    start_ticks(XOSC_HZ / MHZ);                 /* 12 cycles = 0.977 us per tick (2.4 % fast) */

    unreset_block_mask_wait_blocking(RESETS_RESET_PLL_SYS_BITS);
    pll_init(pll_sys, 1, 1474560000u, 5, 1);    /* 294.912 MHz */

    qmi_slow_down();                            /* flash SCK stays 49 MHz at the new clk_sys */
    clock_configure_undivided(clk_sys, CLOCKS_CLK_SYS_CTRL_SRC_VALUE_CLKSRC_CLK_SYS_AUX,
                              CLOCKS_CLK_SYS_CTRL_AUXSRC_VALUE_CLKSRC_PLL_SYS, 294912000u);
    clock_configure_int_divider(clk_peri, 0, CLOCKS_CLK_PERI_CTRL_AUXSRC_VALUE_CLK_SYS, 294912000u, 2);
    return true;
}

/* Blocks whose reset cannot complete without a clock we do not run (ADC, USB,
 * HSTX) or that need XOSC (the PLLs) stay in reset. NOTE: any bus access to a
 * block held in reset stalls the RP2350 bus forever (also kills SWD access). */
#define RESETS_KEEP (RESETS_RESET_ADC_BITS | RESETS_RESET_USBCTRL_BITS | RESETS_RESET_HSTX_BITS |                      RESETS_RESET_PLL_USB_BITS | RESETS_RESET_PLL_SYS_BITS)

void clocks_unreset_peripherals(void)
{
    unreset_block_mask_wait_blocking(RESETS_RESET_BITS & ~RESETS_KEEP);
}

/* SDK runtime-init hooks (weak in the SDK). The default clock init would wait
 * forever for XOSC, which has no clock until the Si5351 is programmed in main(). */
void runtime_init_clocks(void)
{
    clocks_early_rosc();
}

void runtime_init_post_clock_resets(void)
{
    clocks_unreset_peripherals();
}
