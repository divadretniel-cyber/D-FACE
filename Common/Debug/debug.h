/********************************** (C) COPYRIGHT  *******************************
* File Name          : debug.h
* Author             : WCH
* Version            : V1.0.1
* Date               : 2025/09/16
* Description        : This file contains all the functions prototypes for UART
*                      Printf , Delay functions.
*********************************************************************************
* Copyright (c) 2025 Nanjing Qinheng Microelectronics Co., Ltd.
* Attention: This software (modified or not) and binary are used for 
* microcontroller manufactured by Nanjing Qinheng Microelectronics.
*******************************************************************************/
#ifndef __DEBUG_H
#define __DEBUG_H

#ifdef __cplusplus
 extern "C" {
#endif

#include "stdio.h"
#include "ch32h417.h"

/* UART Printf Definition */
#define DEBUG_UART1    1
#define DEBUG_UART8    2
#define DEBUG_UART6    3

/* DEBUG UATR Definition */
#ifndef DEBUG

/* Final board ("Audio Interface BIG"): the only debug UART is USART1 on
 * PB6 (TX) / PB7 (RX), header H3. PA9 is not connected and PB4 is USB-C CC2,
 * so USART8/PB4 must never be used. Both cores print on USART1 - only one
 * core may own it at a time. */
#define DEBUG   DEBUG_UART1

#endif

/* Run Core Definition */
#define Run_Core_V3F         0
#define Run_Core_V5F         1
#define Run_Core_V3FandV5F   2

#ifndef Run_Core
// #define Run_Core   Run_Core_V3FandV5F
#define Run_Core   Run_Core_V5F
// #define Run_Core   Run_Core_V3F
#endif
/* WCH template switch. Only the unused Func_Run_V3F / Func_Run_V5F macros below depend on it: both cores
 * always run in this firmware (V3F starts the V5F, see WAKE_V5F in V3F/User/main.c). */

/* Core start addrress Definition */
#ifndef Core_V3F_StartAddr
#define Core_V3F_StartAddr   0x00000000
#endif

#ifndef Core_V5F_StartAddr
#define Core_V5F_StartAddr   0x00048000   /* = APP_V5F_ADDR in V3F/User/bootflag.h (1 KB aligned) */
#endif

#if ((Run_Core == Run_Core_V3FandV5F) || (Run_Core == Run_Core_V5F)) && defined(Core_V5F) 
#define Func_Run_V5F 1
#define Func_Run_V3F 0
#elif ((Run_Core == Run_Core_V3FandV5F) || (Run_Core == Run_Core_V3F)) && defined(Core_V3F)
#define Func_Run_V5F 0
#define Func_Run_V3F 1
#else
#define Func_Run_V5F 0
#define Func_Run_V3F 0
#endif

extern volatile uint32_t WFE_WkupSource;

void Delay_Init(void);
void Delay_Us (uint32_t n);
void Delay_Ms (uint32_t n);
void USART_Printf_Init(uint32_t baudrate);

#ifdef __cplusplus
}
#endif

#endif 



