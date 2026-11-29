/*
 * rp_swd.c - bit-banged SWD host on PD0 (SWCLK) / PD1 (SWDIO) for the RP2354.
 *
 * RP2350 debug: single SW-DP (ADIv6, DPIDR expected 0x4C013477, TARGETID
 * 0x00040927), core 0 MEM-AP at AP address 0x2000, core 1 at 0x4000. In ADIv6
 * the DP SELECT register holds AP address bits [31:4]; the MEM-AP registers
 * sit at offset 0xD00 (CSW 0xD00, TAR 0xD04, DRW 0xD0C).
 *
 * Bit timing (CMSIS-DAP style): host changes SWDIO while SWCLK is low, target
 * samples on the rising edge; target drives after the rising edge, host
 * samples while SWCLK is low.
 */
#include "debug.h"
#include "board.h"
#include "rp_swd.h"
#include "rp_stub_bin.h"

/* ---------- pin level ---------- */

#define SWCLK_H()   (GPIOD->BSHR = GPIO_Pin_0)
#define SWCLK_L()   (GPIOD->BCR  = GPIO_Pin_0)
#define SWDIO_H()   (GPIOD->BSHR = GPIO_Pin_1)
#define SWDIO_L()   (GPIOD->BCR  = GPIO_Pin_1)
#define SWDIO_IN()  ((GPIOD->INDR & GPIO_Pin_1) ? 1u : 0u)

#ifndef SWD_DELAY
#define SWD_DELAY 6          /* ~1 MHz SWCLK at 93.75 MHz V3F */
#endif

static inline void dly(void)
{
    for (volatile int i = 0; i < SWD_DELAY; i++) { }
}

/* CFGLR nibble: 0x1 = output push-pull, 0x4 = floating input */
static void swdio_out(void) { GPIOD->CFGLR = (GPIOD->CFGLR & ~(0xFu << 4)) | (0x1u << 4); }
static void swdio_in(void)  { GPIOD->CFGLR = (GPIOD->CFGLR & ~(0xFu << 4)) | (0x4u << 4); }

static void pins_init(void)
{
    GPIO_InitTypeDef g = {0};
    RCC_HB2PeriphClockCmd(RCC_HB2Periph_GPIOD, ENABLE);
    SWCLK_L();
    SWDIO_H();
    g.GPIO_Pin   = GPIO_Pin_0 | GPIO_Pin_1;
    g.GPIO_Mode  = GPIO_Mode_Out_PP;
    g.GPIO_Speed = GPIO_Speed_High;
    GPIO_Init(GPIOD, &g);
}

static void pins_release(void)
{
    GPIO_InitTypeDef g = {0};
    g.GPIO_Pin  = GPIO_Pin_0 | GPIO_Pin_1;
    g.GPIO_Mode = GPIO_Mode_IN_FLOATING;
    GPIO_Init(GPIOD, &g);
}

static void write_bits(uint32_t v, int n)
{
    while (n--)
    {
        if (v & 1) SWDIO_H(); else SWDIO_L();
        SWCLK_L(); dly();
        SWCLK_H(); dly();
        v >>= 1;
    }
}

static uint32_t read_bits(int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++)
    {
        SWCLK_L(); dly();
        v |= SWDIO_IN() << i;
        SWCLK_H(); dly();
    }
    return v;
}

static void turnaround(void)
{
    SWCLK_L(); dly();
    SWCLK_H(); dly();
}

static void line_reset(void)
{
    swdio_out();
    write_bits(0xFFFFFFFFu, 32);
    write_bits(0xFFFFFFFFu, 28);   /* 60 cycles high */
    write_bits(0, 4);              /* idle */
}

static void dormant_to_swd(void)
{
    /* SWD -> dormant (in case it is already SWD), then the ADIv5.2 selection
     * alert sequence and the SWD activation code */
    swdio_out();
    line_reset();
    write_bits(0xE3BC, 16);
    write_bits(0xFF, 8);
    write_bits(0x6209F392u, 32);
    write_bits(0x86852D95u, 32);
    write_bits(0xE3DDAFE9u, 32);
    write_bits(0x19BC0EA2u, 32);
    write_bits(0x0, 4);
    write_bits(0x1A, 8);
    line_reset();
}

static void jtag_to_swd(void)
{
    line_reset();
    write_bits(0xE79E, 16);
    line_reset();
}

static int parity32(uint32_t v)
{
    v ^= v >> 16; v ^= v >> 8; v ^= v >> 4; v ^= v >> 2; v ^= v >> 1;
    return (int)(v & 1);
}

/* One SWD transfer. ap = 1 for AP access, addr = A[3:2] byte address (0,4,8,C) */
static int swd_xfer(int ap, int rnw, uint8_t addr, uint32_t *data)
{
    for (int retry = 0; retry < 200; retry++)
    {
        uint8_t a23 = (addr >> 2) & 3;
        uint8_t req = 0x81 | (ap ? 0x02 : 0) | (rnw ? 0x04 : 0) | (a23 << 3);
        int par = ((req >> 1) ^ (req >> 2) ^ (req >> 3) ^ (req >> 4)) & 1;
        req |= (uint8_t)(par << 5);

        swdio_out();
        write_bits(req, 8);
        swdio_in();
        turnaround();
        uint32_t ack = read_bits(3);

        if (ack == 1)   /* OK */
        {
            if (rnw)
            {
                uint32_t v = read_bits(32);
                uint32_t p = read_bits(1);
                turnaround();
                swdio_out();
                write_bits(0, 8);
                if ((int)p != parity32(v)) return SWD_ERR_PARITY;
                if (data) *data = v;
            }
            else
            {
                turnaround();
                swdio_out();
                write_bits(*data, 32);
                write_bits((uint32_t)parity32(*data), 1);
                write_bits(0, 8);
            }
            return SWD_OK;
        }

        /* WAIT / FAULT / no response: finish the turnaround */
        turnaround();
        swdio_out();
        write_bits(0, 8);

        if (ack == 2) continue;          /* WAIT */
        if (ack == 4)                    /* FAULT: clear sticky errors */
        {
            uint32_t abort = 0x1E;
            swdio_out();
            write_bits(0x81, 8);         /* DP write ABORT (addr 0), parity 0 */
            swdio_in(); turnaround(); (void)read_bits(3); turnaround();
            swdio_out(); write_bits(abort, 32); write_bits((uint32_t)parity32(abort), 1); write_bits(0, 8);
        }
        return SWD_ERR_ACK;
    }
    return SWD_ERR_TIMEOUT;
}

#define DP_IDR_ABORT  0x0
#define DP_CTRLSTAT   0x4
#define DP_SELECT     0x8
#define DP_RDBUFF     0xC

static uint32_t s_select = 0xFFFFFFFFu;

static int dp_read(uint8_t a, uint32_t *v)  { return swd_xfer(0, 1, a, v); }
static int dp_write(uint8_t a, uint32_t v)  { return swd_xfer(0, 0, a, &v); }

static int ap_select(uint32_t apreg)
{
    uint32_t sel = apreg & ~0xFu;      /* DPBANKSEL = 0 */
    if (sel == s_select) return SWD_OK;
    int r = dp_write(DP_SELECT, sel);
    if (r == SWD_OK) s_select = sel;
    return r;
}

static int ap_write(uint32_t apreg, uint32_t v)
{
    int r = ap_select(apreg);
    if (r) return r;
    return swd_xfer(1, 0, apreg & 0xC, &v);
}

static int ap_read(uint32_t apreg, uint32_t *v)
{
    int r = ap_select(apreg);
    if (r) return r;
    r = swd_xfer(1, 1, apreg & 0xC, v);   /* posted */
    if (r) return r;
    return dp_read(DP_RDBUFF, v);
}

#define AP0       0x2000u
#define AP_CSW    (AP0 + 0xD00u)
#define AP_TAR    (AP0 + 0xD04u)
#define AP_DRW    (AP0 + 0xD0Cu)

int RPSWD_Connect(uint32_t *dpidr)
{
    uint32_t id = 0, cs = 0;
    int r;

    pins_init();
    s_select = 0xFFFFFFFFu;

    jtag_to_swd();
    r = dp_read(DP_IDR_ABORT, &id);
    if (r != SWD_OK || id == 0 || id == 0xFFFFFFFFu)
    {
        dormant_to_swd();
        r = dp_read(DP_IDR_ABORT, &id);
    }
    if (dpidr) *dpidr = id;
    if (r != SWD_OK) return r;
    if (id == 0 || id == 0xFFFFFFFFu) return SWD_ERR_ID;

    dp_write(DP_IDR_ABORT, 0x1E);                 /* clear sticky flags */
    r = dp_write(DP_SELECT, 0); s_select = 0;     /* DP bank 0 */
    if (r) return r;
    r = dp_write(DP_CTRLSTAT, 0x50000000u);       /* CSYSPWRUPREQ | CDBGPWRUPREQ */
    if (r) return r;
    for (int i = 0; i < 1000; i++)
    {
        r = dp_read(DP_CTRLSTAT, &cs);
        if (r) return r;
        if ((cs & 0xA0000000u) == 0xA0000000u) break;
    }
    if ((cs & 0xA0000000u) != 0xA0000000u)
    {
        printf("SWD: power-up ACK missing, CTRL/STAT=0x%08lX\r\n", (unsigned long)cs);
        return SWD_ERR_TIMEOUT;
    }

    /* MEM-AP: 32-bit, single auto-increment */
    uint32_t csw = 0;
    r = ap_read(AP_CSW, &csw);
    if (r) return r;
    /* 32-bit, single increment, secure transfers (HNONSEC=0): after reset the
     * SAU is off and all RP2350 SRAM is secure-only. Needs SPIDEN (CSW bit 23). */
    csw = (csw & ~(0x3Fu | (1u << 30))) | 0x12u;
    return ap_write(AP_CSW, csw);
}

int RPSWD_MemWrite(uint32_t addr, uint32_t val)
{
    int r = ap_write(AP_TAR, addr);
    if (r) return r;
    return ap_write(AP_DRW, val);
}

int RPSWD_MemRead(uint32_t addr, uint32_t *val)
{
    int r = ap_write(AP_TAR, addr);
    if (r) return r;
    return ap_read(AP_DRW, val);
}

int RPSWD_MemWriteBlock(uint32_t addr, const uint32_t *src, uint32_t words)
{
    int r;
    while (words)
    {
        /* auto-increment is only guaranteed inside a 1 KiB block */
        uint32_t n = (0x400u - (addr & 0x3FFu)) / 4u;
        if (n > words) n = words;
        r = ap_write(AP_TAR, addr);
        if (r) return r;
        r = ap_select(AP_DRW);
        if (r) return r;
        for (uint32_t i = 0; i < n; i++)
        {
            uint32_t v = src[i];
            r = swd_xfer(1, 0, AP_DRW & 0xC, &v);
            if (r) return r;
        }
        addr += n * 4u; src += n; words -= n;
    }
    return SWD_OK;
}

/* ---------- Cortex-M33 core 0 control ---------- */

#define DHCSR  0xE000EDF0u
#define DCRSR  0xE000EDF4u
#define DCRDR  0xE000EDF8u
#define DEMCR  0xE000EDFCu
#define AIRCR  0xE000ED0Cu
#define MPU_CTRL 0xE000ED94u
#define DBGKEY 0xA05F0000u

static int wait_halt(void)
{
    uint32_t v = 0;
    for (int i = 0; i < 1000; i++)
    {
        if (RPSWD_MemRead(DHCSR, &v) == SWD_OK && (v & (1u << 17))) return SWD_OK;
        Delay_Us(50);
    }
    return SWD_ERR_TIMEOUT;
}

int RPSWD_HaltCore0(void)
{
    int r = RPSWD_MemWrite(DHCSR, DBGKEY | 0x3u);   /* C_HALT | C_DEBUGEN */
    if (r) return r;
    return wait_halt();
}

int RPSWD_ResetHaltCore0(void)
{
    uint32_t v;
    int r = RPSWD_HaltCore0();
    if (r) return r;
    r = RPSWD_MemWrite(DEMCR, (1u << 24) | 1u);     /* TRCENA | VC_CORERESET */
    if (r) return r;
    RPSWD_MemWrite(AIRCR, 0x05FA0004u);              /* SYSRESETREQ (no ACK expected to be reliable) */
    Delay_Ms(5);

    /* The DP survives a SYSRESETREQ; reconnect anyway if a transfer fails */
    if (RPSWD_MemRead(DHCSR, &v) != SWD_OK)
    {
        r = RPSWD_Connect(0);
        if (r) return r;
    }
    r = wait_halt();
    RPSWD_MemWrite(DEMCR, (1u << 24));               /* clear VC_CORERESET */
    return r;
}

/* Reset the RP with BOOTSEL (QSPI_SS) held low: the bootrom stays in BOOTSEL
 * mode and never starts the flash image, so even a broken app cannot block
 * the debugger. */
void RPSWD_BootselReset(void)
{
    Board_RP_Bootsel(1);
    Board_RP_Run(0);
    Delay_Ms(10);
    Board_RP_Run(1);
    Delay_Ms(50);
    Board_RP_Bootsel(0);
}

/* Reset-halt, set an FPB breakpoint at addr, run, and report where the core
 * stopped (or that the bus died). */
int RPSWD_RunToBreakpoint(uint32_t addr, uint32_t timeout_ms, uint32_t *pc_out)
{
    uint32_t v = 0;
    int r;
    RPSWD_BootselReset();
    r = RPSWD_Connect(0);
    if (r) return r;
    r = RPSWD_ResetHaltCore0();
    if (r) return r;
    RPSWD_MemWrite(0xE0002000u, 0x3u);                      /* FP_CTRL: KEY | ENABLE */
    RPSWD_MemWrite(0xE0002008u, (addr & ~1u) | 1u);          /* FP_COMP0 */
    RPSWD_MemWrite(DEMCR, (1u << 24) | (1u << 10));          /* TRCENA | VC_HARDERR */
    RPSWD_MemWrite(DHCSR, DBGKEY | 0x1u);                    /* run */
    {
        /* trace: sample the PC as fast as possible, keep the last distinct values */
        uint32_t ring[24], n = 0, last = 0xFFFFFFFFu, pcs = 0;
        for (uint32_t i = 0; i < 200000u; i++)
        {
            r = RPSWD_MemRead(0xE000101Cu, &pcs);
            if (r) break;
            if (pcs != last) { ring[n % 24u] = pcs; n++; last = pcs; }
        }
        printf("PC trace (%lu distinct, rc %d), oldest first:\r\n", (unsigned long)n, r);
        for (uint32_t k = (n > 24u ? n - 24u : 0); k < n; k++)
            printf("  0x%08lX\r\n", (unsigned long)ring[k % 24u]);
        if (r) return r;
    }
    for (uint32_t t = 0; t < timeout_ms; t++)
    {
        Delay_Ms(1);
        r = RPSWD_MemRead(DHCSR, &v);
        if ((t % 250u) == 0 || r)
        {
            uint32_t pcs = 0, clk = 0;
            int r2 = RPSWD_MemRead(0xE000101Cu, &pcs);          /* DWT_PCSR */
            int r3 = RPSWD_MemRead(0x40010044u, &clk);          /* CLK_SYS_SELECTED */
            printf("  t=%4lu ms DHCSR=0x%08lX(%d) PCSR=0x%08lX(%d) CLK_SYS_SEL=0x%lX(%d)\r\n",
                   (unsigned long)t, (unsigned long)v, r, (unsigned long)pcs, r2, (unsigned long)clk, r3);
        }
        if (r) return r;                                     /* bus dead */
        if (v & (1u << 17))
        {
            RPSWD_ReadCoreReg(15, pc_out);
            RPSWD_MemWrite(0xE0002008u, 0);
            return SWD_OK;
        }
    }
    return SWD_ERR_TIMEOUT;
}

int RPSWD_ReadCoreReg(uint32_t sel, uint32_t *val)
{
    uint32_t v = 0;
    int r = RPSWD_MemWrite(DCRSR, sel);
    if (r) return r;
    for (int i = 0; i < 100; i++)
    {
        if (RPSWD_MemRead(DHCSR, &v) == SWD_OK && (v & (1u << 16)))
            return RPSWD_MemRead(DCRDR, val);
    }
    return SWD_ERR_TIMEOUT;
}

int RPSWD_ResumeCore0(void)
{
    /* clear halt, keep debug enabled off so the core runs freely */
    int r = RPSWD_MemWrite(DHCSR, DBGKEY | 0x1u);
    if (r) return r;
    return RPSWD_MemWrite(DHCSR, DBGKEY);
}

static int core_write_reg(uint32_t sel, uint32_t val)
{
    uint32_t v = 0;
    int r = RPSWD_MemWrite(DCRDR, val);
    if (r) return r;
    r = RPSWD_MemWrite(DCRSR, sel | (1u << 16));
    if (r) return r;
    for (int i = 0; i < 100; i++)
    {
        if (RPSWD_MemRead(DHCSR, &v) == SWD_OK && (v & (1u << 16))) return SWD_OK;
    }
    return SWD_ERR_TIMEOUT;
}

/* ---------- flash through the RAM stub ---------- */

#define STUB_MBOX   0x20001000u
#define STUB_BUF    0x20002000u
#define MB_CMD      (STUB_MBOX + 0x00u)
#define MB_ADDR     (STUB_MBOX + 0x04u)
#define MB_LEN      (STUB_MBOX + 0x08u)
#define MB_STATUS   (STUB_MBOX + 0x0Cu)
#define MB_RESULT   (STUB_MBOX + 0x10u)
#define MB_MAGIC    (STUB_MBOX + 0x14u)
#define ST_READY    0x52454459u
#define ST_OK       0x00004F4Bu

uint32_t Crc32_Update(uint32_t crc, const uint8_t *p, uint32_t n)
{
    crc = ~crc;
    while (n--)
    {
        crc ^= *p++;
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static int stub_cmd(uint32_t cmd, uint32_t addr, uint32_t len, uint32_t *result, uint32_t timeout_ms)
{
    uint32_t v = 1;
    int r;
    if ((r = RPSWD_MemWrite(MB_ADDR, addr))) return r;
    if ((r = RPSWD_MemWrite(MB_LEN, len))) return r;
    if ((r = RPSWD_MemWrite(MB_STATUS, 0))) return r;
    if ((r = RPSWD_MemWrite(MB_CMD, cmd))) return r;
    for (uint32_t t = 0; t < timeout_ms * 10u; t++)
    {
        if ((r = RPSWD_MemRead(MB_CMD, &v))) return r;
        if (v == 0) break;
        Delay_Us(100);
    }
    if (v != 0) return SWD_ERR_TIMEOUT;
    if ((r = RPSWD_MemRead(MB_STATUS, &v))) return r;
    if (v != ST_OK) return SWD_ERR_STUB;
    if (result) return RPSWD_MemRead(MB_RESULT, result);
    return SWD_OK;
}

int RPFlash_Begin(void)
{
    uint32_t id = 0, v = 0;
    int r;

    RPSWD_BootselReset();

    r = RPSWD_Connect(&id);
    printf("SWD: DPIDR=0x%08lX (%d)\r\n", (unsigned long)id, r);
    if (r) return r;

    r = RPSWD_ResetHaltCore0();
    printf("SWD: reset-halt core0 %s\r\n", r ? "FAILED, trying plain halt" : "ok");
    if (r)
    {
        r = RPSWD_HaltCore0();
        if (r) return r;
    }

    {
        uint32_t dh = 0, cs = 0, csw = 0, m = 0;
        int r1 = RPSWD_MemRead(DHCSR, &dh);
        int r2 = dp_read(DP_CTRLSTAT, &cs);
        int r3 = ap_read(AP_CSW, &csw);
        int r4 = RPSWD_MemRead(0x20000000u, &m);
        printf("SWD: DHCSR=0x%08lX(%d) CTRLSTAT=0x%08lX(%d) CSW=0x%08lX(%d) SRAM0=0x%08lX(%d)\r\n",
               (unsigned long)dh, r1, (unsigned long)cs, r2, (unsigned long)csw, r3, (unsigned long)m, r4);
    }
    r = RPSWD_MemWrite(MPU_CTRL, 0);                  /* secure MPU off */
    printf("SWD: MPU_CTRL write %d\r\n", r);
    r = RPSWD_MemWrite(MB_MAGIC, 0);
    printf("SWD: SRAM write %d\r\n", r);
    if (r)
    {
        uint32_t cs = 0;
        dp_read(DP_CTRLSTAT, &cs);
        printf("SWD: CTRLSTAT after fault 0x%08lX\r\n", (unsigned long)cs);
        return r;
    }
    RPSWD_MemWrite(MB_STATUS, 0);
    RPSWD_MemWrite(MB_CMD, 0);

    r = RPSWD_MemWriteBlock(RP_STUB_LOAD_ADDR, rp_stub_bin, sizeof(rp_stub_bin) / 4);
    printf("SWD: stub load %d\r\n", r);
    if (r) return r;
    /* verify the stub image */
    for (uint32_t i = 0; i < sizeof(rp_stub_bin) / 4; i++)
    {
        if ((r = RPSWD_MemRead(RP_STUB_LOAD_ADDR + 4u * i, &v))) return r;
        if (v != rp_stub_bin[i])
        {
            printf("SWD: stub verify mismatch at word %lu (0x%08lX != 0x%08lX)\r\n",
                   (unsigned long)i, (unsigned long)v, (unsigned long)rp_stub_bin[i]);
            return SWD_ERR_STUB;
        }
    }

    if ((r = core_write_reg(13, 0x20040000u))) return r;           /* SP */
    if ((r = core_write_reg(15, RP_STUB_LOAD_ADDR))) return r;      /* PC */
    if ((r = core_write_reg(16, 0x01000000u))) return r;           /* xPSR: Thumb */
    if ((r = core_write_reg(20, 0x00000001u))) return r;           /* CONTROL=0, PRIMASK=1 */

    /* run with interrupts masked: set MASKINTS while halted, then release halt */
    RPSWD_MemWrite(DHCSR, DBGKEY | 0xBu);
    RPSWD_MemWrite(DHCSR, DBGKEY | 0x9u);

    for (int i = 0; i < 200; i++)
    {
        Delay_Ms(1);
        if (RPSWD_MemRead(MB_STATUS, &v) == SWD_OK && v != 0) break;
    }
    if (v != ST_READY)
    {
        uint32_t res = 0, pc = 0;
        RPSWD_MemRead(MB_RESULT, &res);
        RPSWD_HaltCore0();
        RPSWD_MemWrite(DCRSR, 15);
        Delay_Us(100);
        RPSWD_MemRead(DCRDR, &pc);
        printf("SWD: stub not ready, status=0x%08lX result=0x%08lX PC=0x%08lX\r\n",
               (unsigned long)v, (unsigned long)res, (unsigned long)pc);
        {
            static const uint32_t regs[] = { 0xE000ED28u, 0xE000ED2Cu, 0xE000ED34u, 0xE000ED38u,
                                             0xE000EDE4u, 0xE000EDE8u, 0xE000ED08u, MB_MAGIC };
            static const char *names[] = { "CFSR", "HFSR", "MMFAR", "BFAR", "SFSR", "SFAR", "VTOR", "magic" };
            uint32_t sp = 0, x = 0;
            for (int i = 0; i < 8; i++)
            {
                RPSWD_MemRead(regs[i], &x);
                printf("  %-5s 0x%08lX\r\n", names[i], (unsigned long)x);
            }
            RPSWD_MemWrite(DCRSR, 13);
            Delay_Us(100);
            RPSWD_MemRead(DCRDR, &sp);
            printf("  SP    0x%08lX\r\n", (unsigned long)sp);
            for (int i = 0; i < 8; i++)
            {
                RPSWD_MemRead(sp + 4u * i, &x);
                printf("  [SP+%02d] 0x%08lX\r\n", 4 * i, (unsigned long)x);
            }
        }
        return SWD_ERR_STUB;
    }
    printf("SWD: flash stub running\r\n");
    return SWD_OK;
}

int RPFlash_Erase(uint32_t offs, uint32_t len)
{
    return stub_cmd(1, offs, len, 0, 5000);
}

int RPFlash_Program(uint32_t offs, const uint8_t *data, uint32_t len)
{
    int r = RPSWD_MemWriteBlock(STUB_BUF, (const uint32_t *)data, len / 4u);
    if (r) return r;
    return stub_cmd(2, offs, len, 0, 2000);
}

int RPFlash_Crc(uint32_t offs, uint32_t len, uint32_t *crc)
{
    return stub_cmd(3, offs, len, crc, 10000);
}

void RPFlash_End(void)
{
    pins_release();
    Board_RP_Run(0);
    Delay_Ms(10);
    Board_RP_Run(1);       /* boot the new image */
}
