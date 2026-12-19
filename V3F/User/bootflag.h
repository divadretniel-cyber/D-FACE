#ifndef BOOTFLAG_H
#define BOOTFLAG_H
/*
 * Shared between the USB bootloader (Boot/) and the V3F application.
 *
 * Flash layout (code flash, CPU addresses; the flash controller uses the 0x08000000 alias):
 *   0x00000 - 0x07FFF   bootloader (32 KB)
 *   0x08000 - 0x3FFFF   V3F application (224 KB; runs from the 224 KB RAM_CODE, Link_v3f.ld)
 *   0x40000 - 0x47FFF   user settings (settings.c), never touched by the bootloader:
 *                       0x40000 settings, 0x42000 parametric EQ, 0x44000 EQ presets,
 *                       0x46000 input effects (one page each)
 *   0x48000 - 0x87FFF   V5F application (256 KB; code runs from the 128 KB ITCM) - Core_V5F_StartAddr
 *   0x88000 - 0xEFFFF   free (960 KB code flash, DBMODE = 1)
 * (until 2026-11-14: V3F 96 KB at 0x08000, V5F 128 KB at 0x20000)
 *
 * Update request: the application writes BOOTFLAG_MAGIC to BOOTFLAG_ADDR and resets.
 * BOOTFLAG_ADDR is the last 16 bytes of the V3F shared SRAM; both linker scripts end the
 * RAM region (and the stack) below it, and SRAM survives a software reset.
 */
#include <stdint.h>

#define BOOT_FLASH_ALIAS    0x08000000u
#define BOOT_SIZE           0x00008000u
#define APP_V3F_ADDR        0x00008000u
#define APP_V3F_SIZE        0x00038000u
#define APP_V5F_ADDR        0x00048000u
#define APP_V5F_SIZE        0x00040000u

#define SETTINGS_ADDR       0x00040000u   /* one erase page of user settings (settings.c) */
#define PEQ_ADDR            0x00042000u   /* one erase page: parametric EQ (peq.c) */
#define PEQ_PRESET_ADDR     0x00044000u   /* one erase page: EQ presets (peq.c) */
#define FX_ADDR             0x00046000u   /* one erase page: input effects (fx.c) */

#define BOOTFLAG_ADDR       0x2017FFF0u
#define BOOTFLAG_MAGIC      0xB007F1A5u
#define BOOTFLAG            (*(volatile uint32_t *)BOOTFLAG_ADDR)

#endif
