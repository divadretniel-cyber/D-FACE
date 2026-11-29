/*
 * RP2354 RAM flash stub, loaded by the CH32H417 (V3F) over SWD.
 *
 * The CH32 resets the RP, halts core 0 at the reset vector, writes this binary
 * to SRAM at 0x20000000, sets SP/PC and resumes it. The stub then serves
 * commands through a mailbox in SRAM. It uses only the bootrom flash routines
 * and runs on the ring oscillator (the Si5351 / XIN clock is not needed).
 *
 * Mailbox protocol (all words, see STUB_MBOX):
 *   CH32 writes addr/len (and data into STUB_BUF), then cmd.
 *   Stub executes, writes result + status, then clears cmd.
 */
#include <stdint.h>
#include <stddef.h>

#define STUB_MBOX   0x20001000u
#define STUB_BUF    0x20002000u      /* up to 64 KiB */

#define CMD_ERASE   1u   /* addr = flash offset, len multiple of 4 KiB */
#define CMD_PROGRAM 2u   /* addr = flash offset, len multiple of 256, data in STUB_BUF */
#define CMD_CRC     3u   /* CRC32 of flash [addr, addr+len) read through XIP */
#define CMD_READ    4u   /* copy flash [addr, addr+len) into STUB_BUF */

#define ST_BOOT     0x00000000u
#define ST_READY    0x52454459u      /* 'REDY' */
#define ST_OK       0x00004F4Bu
#define ST_ERR      0x00455252u

typedef struct {
    volatile uint32_t cmd;
    volatile uint32_t addr;
    volatile uint32_t len;
    volatile uint32_t status;
    volatile uint32_t result;
    volatile uint32_t magic;          /* 'RPST' once running */
} mbox_t;

#define MBOX ((mbox_t *)STUB_MBOX)

#define ROM_CODE(a, b)   ((uint32_t)(a) | ((uint32_t)(b) << 8))
#define RT_FLAG_FUNC_ARM_SEC 0x0004u

typedef void *(*rom_lookup_fn)(uint32_t code, uint32_t mask);
typedef void (*rom_void_fn)(void);
typedef void (*rom_erase_fn)(uint32_t addr, size_t count, uint32_t block_size, uint8_t block_cmd);
typedef void (*rom_prog_fn)(uint32_t addr, const uint8_t *data, size_t count);
typedef int  (*rom_state_reset_fn)(uint32_t flags);

static void *rom_func(uint32_t code)
{
    rom_lookup_fn lookup = (rom_lookup_fn)(uintptr_t)(*(volatile uint16_t *)0x16u);
    return lookup(code, RT_FLAG_FUNC_ARM_SEC);
}

static rom_void_fn  f_connect, f_exit_xip, f_flush, f_enter_xip;
static rom_erase_fn f_erase;
static rom_prog_fn  f_prog;

static void to_cmd_mode(void)
{
    f_connect();
    f_exit_xip();
}

static void to_xip_mode(void)
{
    f_flush();
    f_enter_xip();
}

static uint32_t crc32(const volatile uint8_t *p, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    while (n--)
    {
        c ^= *p++;
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

__attribute__((noreturn, section(".entry"))) void stub_entry(void)
{
    __asm volatile ("cpsid i");

    /* We are entered straight from the reset vector (debugger reset-halt), so the
     * bootrom has not run its own init yet. Bootrom functions use the RCP
     * (coprocessor 7, canary/glitch checks), which faults (NOCP) until it is
     * enabled in CPACR, and its checks fault until the salt registers are written.
     * Enable CP0 (GPIOC), CP4 (DCP), CP7 (RCP) and FPU, then seed both salts. */
    *(volatile uint32_t *)0xE000ED88u |= 0x00F0FFFFu;
    __asm volatile ("dsb\n isb");
    {
        uint32_t z = 0;
        __asm volatile ("mcrr p7, #8, %0, %0, c0\n"
                        "mcrr p7, #8, %0, %0, c1" :: "r"(z));
    }

    /* watchdog off (WATCHDOG_CTRL ENABLE, atomic clear alias) */
    *(volatile uint32_t *)(0x400d8000u + 0x3000u) = (1u << 30);

    {
        rom_state_reset_fn sr = (rom_state_reset_fn)rom_func(ROM_CODE('S', 'R'));
        rom_void_fn ra = (rom_void_fn)rom_func(ROM_CODE('R', 'A'));
        if (sr) sr(0x07u);
        if (ra) ra();
    }

    f_connect   = (rom_void_fn)rom_func(ROM_CODE('I', 'F'));
    f_exit_xip  = (rom_void_fn)rom_func(ROM_CODE('E', 'X'));
    f_flush     = (rom_void_fn)rom_func(ROM_CODE('F', 'C'));
    f_enter_xip = (rom_void_fn)rom_func(ROM_CODE('C', 'X'));
    f_erase     = (rom_erase_fn)rom_func(ROM_CODE('R', 'E'));
    f_prog      = (rom_prog_fn)rom_func(ROM_CODE('R', 'P'));

    MBOX->cmd = 0;
    MBOX->magic = 0x52505354u;   /* 'RPST' */
    if (!f_connect || !f_exit_xip || !f_flush || !f_enter_xip || !f_erase || !f_prog)
    {
        MBOX->status = ST_ERR;
        MBOX->result = 0xDEAD0001u;
        for (;;) __asm volatile ("wfe");
    }
    MBOX->status = ST_READY;

    for (;;)
    {
        uint32_t cmd = MBOX->cmd;
        if (cmd == 0) continue;

        uint32_t addr = MBOX->addr, len = MBOX->len, st = ST_OK, res = 0;

        switch (cmd)
        {
            case CMD_ERASE:
                to_cmd_mode();
                f_erase(addr, len, 1u << 16, 0xD8);
                to_xip_mode();
                break;
            case CMD_PROGRAM:
                to_cmd_mode();
                f_prog(addr, (const uint8_t *)STUB_BUF, len);
                to_xip_mode();
                break;
            case CMD_CRC:
                to_xip_mode();
                res = crc32((const volatile uint8_t *)(0x10000000u + addr), len);
                break;
            case CMD_READ:
                to_xip_mode();
                for (uint32_t i = 0; i < len; i++)
                    ((volatile uint8_t *)STUB_BUF)[i] = ((const volatile uint8_t *)(0x10000000u + addr))[i];
                break;
            default:
                st = ST_ERR;
                break;
        }
        MBOX->result = res;
        MBOX->status = st;
        __asm volatile ("dsb");
        MBOX->cmd = 0;
    }
}
