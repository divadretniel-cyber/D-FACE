/********************************** (C) COPYRIGHT *******************************
* File Name          : ch32h417_it.c
* Author             : WCH
* Version            : V1.0.0
* Date               : 2025/03/01
* Description        : Main Interrupt Service Routines.
*********************************************************************************
* Copyright (c) 2025 Nanjing Qinheng Microelectronics Co., Ltd.
* Attention: This software (modified or not) and binary are used for 
* microcontroller manufactured by Nanjing Qinheng Microelectronics.
*******************************************************************************/
#include "ch32h417_it.h"

void NMI_Handler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void HardFault_Handler(void) __attribute__((interrupt("WCH-Interrupt-fast")));

/*********************************************************************
 * @fn      NMI_Handler
 *
 * @brief   This function handles NMI exception.
 *
 * @return  none
 */
void NMI_Handler(void)
{
  while (1)
  {
  }
}

/*********************************************************************
 * @fn      HardFault_Handler
 *
 * @brief   This function handles Hard Fault exception.
 *
 * @return  none
 */
void HardFault_Handler(void)
{
  /* Diagnostic added 2026-09-08 while chasing a reliable reboot right
   * after AES67's first Announce send - several
   * targeted fixes (removing a risky hardware-timestamp code path,
   * bumping the stack, disabling a redundant ISR call) all failed to
   * change the crash at all, so proving what kind of reset this even is
   * takes priority over guessing at more fixes. mcause/mepc/mtval are
   * the RISC-V trap CSRs (this core's equivalent of ARM's fault status
   * registers) - mcause decodes the exception type (e.g. illegal
   * instruction, load/store access fault) and mepc is the faulting
   * instruction's address, which can be cross-referenced against the
   * .map/.lst file to find exactly what code faulted. */
  unsigned long mcause, mepc, mtval;
  __asm volatile("csrr %0, mcause" : "=r"(mcause));
  __asm volatile("csrr %0, mepc"   : "=r"(mepc));
  __asm volatile("csrr %0, mtval"  : "=r"(mtval));
  printf("\r\n*** HardFault: mcause=0x%08lX mepc=0x%08lX mtval=0x%08lX ***\r\n",
         mcause, mepc, mtval);

  NVIC_SystemReset();
  while (1)
  {
  }
}

