/*
 * ch32h417_it.c (V5F) - exception handlers.
 */
#include "ch32h417_it.h"
#include "debug.h"

void NMI_Handler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void HardFault_Handler(void) __attribute__((interrupt("WCH-Interrupt-fast")));

void NMI_Handler(void)
{
    while (1)
    {
    }
}

void HardFault_Handler(void)
{
    unsigned long mcause, mepc, mtval;
    __asm volatile("csrr %0, mcause" : "=r"(mcause));
    __asm volatile("csrr %0, mepc"   : "=r"(mepc));
    __asm volatile("csrr %0, mtval"  : "=r"(mtval));
    printf("\r\n*** V5F HardFault: mcause=0x%08lX mepc=0x%08lX mtval=0x%08lX ***\r\n",
           mcause, mepc, mtval);
    while (1)
    {
    }
}
