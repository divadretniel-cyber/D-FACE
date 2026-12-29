/*
 * V3F main - "Audio Interface BIG" (D-FACE): start-up, console, front panel.
 *
 * What this image does:
 *   1. SystemInit(): VIO18 -> 3.3 V software mode (first thing), then clocks.
 *   2. Board_SafeInit(): every actuator into a harmless state, RP2354 held in reset.
 *   3. Debug console on USART1 PB6 (TX) / PB7 (RX), header H3, 115200 8N1, mirrored to the USB console.
 *   4. Starts the RP2354 and wakes the V5F core (USB audio, TDM link to the RP2354, network).
 *   5. Main loop: console and web-page commands, encoder and button, display menu / LEDs (ui.c).
 */
#include "debug.h"
#include <stdlib.h>
#include <string.h>
#include "board.h"
#include "rp_swd.h"
#include "front.h"
#include "ui.h"
#include "peq.h"
#include "fx.h"
#include "bootflag.h"
#include "ipc_shared.h"

/* Restart into the USB bootloader (Boot/): flag in the reserved SRAM word, then system reset.
 * Used by the GUI (Settings -> Update) and the console ('B'); later also by a USB request. */
void App_EnterBootloader(void)
{
    printf("Restarting into the USB bootloader...\r\n");
    Delay_Ms(20);
    __disable_irq();
    BOOTFLAG = BOOTFLAG_MAGIC;
    NVIC_SystemReset();
    while (1) { }
}

#define WAKE_V5F        1      /* V5F = audio core: TDM link to the RP (V5F/User/tdm_link.c) */

int _write(int fd, char *buf, int size);   /* debug.c */

/* Console RX: USART1 RXNE interrupt -> ring buffer (polling in the 1 ms main
 * loop overran the 1-byte RX register on fast bursts). */
#define CON_RX_SIZE 8192u
static volatile uint8_t  s_conRx[CON_RX_SIZE];
static volatile uint32_t s_conHead, s_conTail;

void USART1_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void USART1_IRQHandler(void)
{
    while (USART_GetFlagStatus(USART1, USART_FLAG_RXNE) != RESET ||
           USART_GetFlagStatus(USART1, USART_FLAG_ORE) != RESET)
    {
        uint8_t c = (uint8_t)USART_ReceiveData(USART1);
        uint32_t h = s_conHead, n = (h + 1u) % CON_RX_SIZE;
        if (n != s_conTail) { s_conRx[h] = c; s_conHead = n; }
    }
}

static int con_getc(void)
{
    uint32_t t = s_conTail;
    if (t != s_conHead)
    {
        int c = s_conRx[t];
        s_conTail = (t + 1u) % CON_RX_SIZE;
        return c;
    }
    /* keys typed on the USB console (V5F CDC -> shared SRAM) */
    if (SHM.magic == IPC_MAGIC)
    {
        uint32_t rt = SHM.con_rx_tail % SHM_CON_RX_SIZE;
        if (rt != SHM.con_rx_head % SHM_CON_RX_SIZE)
        {
            int c = SHM.con_rx[rt];
            SHM.con_rx_tail = (rt + 1u) % SHM_CON_RX_SIZE;
            return c;
        }
    }
    return -1;
}

/* printf mirror to the USB console (debug.c hook): copied into the shared ring, the V5F
 * sends it out on the CDC port. Never blocks: drops output while the ring is full. */
void Debug_Mirror(const char *buf, int size)
{
    if (SHM.magic != IPC_MAGIC) return;
    uint32_t h = SHM.con_tx_head % SHM_CON_TX_SIZE, t = SHM.con_tx_tail % SHM_CON_TX_SIZE;
    for (int i = 0; i < size; i++)
    {
        uint32_t nh = (h + 1u) % SHM_CON_TX_SIZE;
        if (nh == t) break;
        SHM.con_tx[h] = (uint8_t)buf[i];
        h = nh;
    }
    SHM.con_tx_head = h;
}

static void con_rx_init(void)
{
    USART_ITConfig(USART1, USART_IT_RXNE, ENABLE);
    NVIC_EnableIRQ(USART1_IRQn);
}
#include "version.h"
#define FW_VERSION      AIF_VERSION " (" __DATE__ " " __TIME__ ")"

static int s_phantomPending;   /* 0, or 1/2 = waiting for 'Y' */
static int s_encMonitor = 1;

static void print_help(void)
{
    printf("\r\nCommands:\r\n");
    printf("  h  help                    s  status\r\n");
    printf("  r  RP2354 RUN toggle       b  RP BOOTSEL hold-low toggle (then r twice)\r\n");
    printf("  1-4 toggle SW_OUT1-4 relay (each toggle = one coil pulse)\r\n");
    printf("  5/6 toggle PAD_1 / PAD_2 relay\r\n");
    printf("  7/8 phantom 1 / 2 on/off (asks for Y before switching ON)\r\n");
    printf("  0  all phantom OFF         e  encoder monitor on/off\r\n");
    printf("  t  send \"hello\\n\" to the RP control UART\r\n");
    printf("  w  SWD test: connect to the RP2354, halt core 0, read chip ID\r\n");
    printf("  q  reset the RP and count its start-up pulses on the IRQ line\r\n");
    printf("  F  flash the RP2354 (binary upload, tools/rpflash.py, UART console only)\r\n");
    printf("  L  WS2812 pattern: off/red/green/blue/white/rainbow/index (cycles)\r\n");
    printf("  D  display test pattern: red/green/blue/white/bars/geometry (cycles), U = back to the UI\r\n");
    printf("  O  display orientation test (cycles landscape/180/portrait/180 with the geometry pattern)\r\n");
    printf("  B  restart into the USB bootloader (python tools/usbflash.py ...)\r\n");
    printf("  k  V5F TDM link status (RP <-> MCU, DMA)\r\n");
    printf("  a  RTA band levels from the V5F FFT (0..255 = -60..0 dB)\r\n");
    printf("  E  network/AES67 status (Enter); El list streams, Er<n>/Er/Er- receive n/auto/off,\r\n"
           "     Ed<ms> playout delay, Ep<n> PTP priority1, Ea<0|1|2> audio source none/USB/AES67\r\n");
    printf("  l  link test on/off (pattern in all slots both ways, audio muted)\r\n");
    printf("  X  replace the USB bootloader itself (python tools/bootflash.py)\r\n");
    printf("  n  NJW1195 input (both ch): mute/input 1 (XLR mic)/input 2 (TRS Hi-Z) (cycles)\r\n");
    printf("  +/- NJW1195 volume both ch +/-3 dB (0 dB at boot)\r\n");
}

static void print_reset_cause(void)
{
    printf(" Reset cause  :%s%s%s%s%s%s\r\n",
           RCC_GetFlagStatus(RCC_FLAG_PORRST)   ? " POR"   : "",
           RCC_GetFlagStatus(RCC_FLAG_PINRST)   ? " PIN"   : "",
           RCC_GetFlagStatus(RCC_FLAG_SFTRST)   ? " SOFT"  : "",
           RCC_GetFlagStatus(RCC_FLAG_IWDGRST)  ? " IWDG"  : "",
           RCC_GetFlagStatus(RCC_FLAG_WWDGRST)  ? " WWDG"  : "",
           RCC_GetFlagStatus(RCC_FLAG_LKUPRSTF) ? " LOCKUP": "");
    RCC_ClearFlag();
}

static void print_status(void)
{
    cc_level_t cc1 = Board_ReadCC(1), cc2 = Board_ReadCC(2);

    printf("\r\n--- status ---\r\n");
    printf(" Uptime       : %lu ms (TIM6)\r\n", (unsigned long)Board_Millis());
    printf(" HSE ready    : %s (SystemClk %lu Hz, V3F %lu Hz)\r\n",
           RCC_GetFlagStatus(RCC_FLAG_HSERDY) ? "yes" : "NO - running on HSI",
           (unsigned long)SystemClock, (unsigned long)SystemCoreClock);
    Board_VIO18Report();
    printf(" PoE detect   : %s\r\n", Board_PoE() ? "PoE flyback running" : "no PoE");
    printf(" USB-C CC1    : %s\r\n", Board_CCName(cc1));
    printf(" USB-C CC2    : %s\r\n", Board_CCName(cc2));
    {
        cc_level_t c = (cc1 > cc2) ? cc1 : cc2;
        const char *budget =
            Board_PoE()     ? "PoE (~1.4 A on 5 V)" :
            (c == CC_3A0)   ? "3.0 A - OK" :
            (c == CC_1A5)   ? "1.5 A - OK for typical load, not worst case" :
            (c == CC_DEFAULT) ? "default USB 0.5/0.9 A - NOT enough for the full board" :
                              "no host seen on CC (powered from elsewhere?)";
        printf(" 5 V budget   : %s\r\n", budget);
    }
    printf(" RP2354       : %s, BOOTSEL %s, IRQ line %u\r\n",
           Board_RP_IsRunning() ? "RUNNING" : "held in reset",
           GPIO_ReadOutputDataBit(RP_BOOTSEL_PORT, RP_BOOTSEL_PIN) ? "released" : "HELD LOW",
           (unsigned)GPIO_ReadInputDataBit(RP_IRQ_PORT, RP_IRQ_PIN));
    for (int i = 0; i < RELAY_COUNT; i++)
        printf(" Relay %-24s FBC=%d\r\n", Board_RelayName(i), Board_RelayLevel(i));
    printf(" Phantom      : 1=%s 2=%s\r\n",
           Board_PhantomState(1) ? "ON" : "off", Board_PhantomState(2) ? "ON" : "off");
    {
        uint8_t e = Board_EncoderRaw();
        printf(" Encoder raw  : A=%u B=%u SW=%s\r\n", e & 1, (e >> 1) & 1, (e & 4) ? "up" : "PRESSED");
    }
    printf("--------------\r\n");
}


/* ---------- RP2354 flashing over SWD ---------- */

static int uart_getc_timeout(uint32_t ms)
{
    for (uint32_t t = 0; t < ms * 20u; t++)
    {
        int c = con_getc();
        if (c >= 0) return c;
        Delay_Us(50);
    }
    return -1;
}

static int uart_read(uint8_t *dst, uint32_t n, uint32_t ms)
{
    for (uint32_t i = 0; i < n; i++)
    {
        int c = uart_getc_timeout(ms);
        if (c < 0) return -1;
        dst[i] = (uint8_t)c;
    }
    return 0;
}

/* Reset the RP and count start-up progress pulses on the IRQ line (PE5) */
static void rp_stage_count(void)
{
    uint32_t edges = 0, last = 0;
    Board_RP_Run(0);
    Delay_Ms(10);
    Board_RP_Run(1);
    for (uint32_t i = 0; i < 60000000u; i++)
    {
        uint32_t v = GPIOE->INDR & GPIO_Pin_5;
        if (v && !last) edges++;
        last = v;
    }
    printf("RP start-up pulses on IRQ: %lu, IRQ now %u\r\n", (unsigned long)edges,
           (unsigned)GPIO_ReadInputDataBit(RP_IRQ_PORT, RP_IRQ_PIN));
}

static void swd_test(void)
{
    uint32_t id = 0, v = 0;
    int r;
    static const struct { uint32_t a; const char *n; } regs[] = {
        { 0x40000000u, "SYSINFO CHIP_ID" },
        { 0x40048000u, "XOSC CTRL" },
        { 0x40048004u, "XOSC STATUS" },
        { 0x4004800Cu, "XOSC STARTUP" },
        { 0x40048010u, "XOSC COUNT" },
        { 0x40010030u, "CLK_REF_CTRL" },
        { 0x40010038u, "CLK_REF_SELECTED" },
        { 0x4001003Cu, "CLK_SYS_CTRL" },
        { 0x40010044u, "CLK_SYS_SELECTED" },
        { 0x40010048u, "CLK_PERI_CTRL" },
        { 0x40050000u, "PLL_SYS CS" },
        { 0x40020008u, "RESETS RESET_DONE" },
        { 0x400280E4u, "GPIO28 CTRL" },
        { 0x40070024u, "UART0 IBRD" },
        { 0x40070030u + 0x00u, "" },
    };
    int halted;
    if (!Board_RP_IsRunning()) { Board_RP_Run(1); Delay_Ms(20); }
    r = RPSWD_Connect(&id);
    printf("SWD connect: %d  DPIDR=0x%08lX\r\n", r, (unsigned long)id);
    if (r) return;
    r = RPSWD_HaltCore0();
    halted = (r == 0);
    printf("Halt core0: %d\r\n", r);
    if (halted)
    {
        uint32_t pc = 0, lr = 0, sp = 0;
        RPSWD_ReadCoreReg(15, &pc);
        RPSWD_ReadCoreReg(14, &lr);
        RPSWD_ReadCoreReg(13, &sp);
        printf("PC=0x%08lX LR=0x%08lX SP=0x%08lX\r\n", (unsigned long)pc, (unsigned long)lr, (unsigned long)sp);
    }
    for (unsigned i = 0; i < sizeof(regs) / sizeof(regs[0]) - 1; i++)
    {
        r = RPSWD_MemRead(regs[i].a, &v);
        printf("  %-18s 0x%08lX (%d)\r\n", regs[i].n, (unsigned long)v, r);
    }
    if (halted)
    {
        RPSWD_ResumeCore0();
        printf("RP core 0 resumed\r\n");
    }
}

static uint32_t s_chunk[4096 / 4];

static void rp_flash_upload(void)
{
    uint8_t hdr[12];
    uint32_t len, crc, offs = 0, run = 0, got = 0;
    int r;

    printf("RPFLASH READY\r\n");
    if (uart_read(hdr, 12, 5000) || hdr[0] != 'R' || hdr[1] != 'P' || hdr[2] != 'F' || hdr[3] != 'W')
    {
        printf("RPFLASH FAIL no header\r\n");
        return;
    }
    len = hdr[4] | (hdr[5] << 8) | (hdr[6] << 16) | ((uint32_t)hdr[7] << 24);
    crc = hdr[8] | (hdr[9] << 8) | (hdr[10] << 16) | ((uint32_t)hdr[11] << 24);
    printf("image %lu bytes, crc 0x%08lX\r\n", (unsigned long)len, (unsigned long)crc);
    if (len == 0 || len > 2u * 1024u * 1024u) { printf("RPFLASH FAIL bad length\r\n"); return; }

    r = RPFlash_Begin();
    if (r) { printf("RPFLASH FAIL swd %d\r\n", r); RPFlash_End(); return; }

    r = RPFlash_Erase(0, (len + 4095u) & ~4095u);
    printf("erase: %d\r\n", r);
    if (r) { printf("RPFLASH FAIL erase\r\n"); RPFlash_End(); return; }

    while (offs < len)
    {
        uint32_t n = len - offs;
        if (n > 4096u) n = 4096u;
        printf("#K\r\n");
        if (uart_read((uint8_t *)s_chunk, n, 3000)) { printf("RPFLASH FAIL rx timeout at %lu\r\n", (unsigned long)offs); RPFlash_End(); return; }
        run = Crc32_Update(run, (uint8_t *)s_chunk, n);
        uint32_t pn = (n + 255u) & ~255u;
        for (uint32_t i = n; i < pn; i++) ((uint8_t *)s_chunk)[i] = 0xFF;
        r = RPFlash_Program(offs, (uint8_t *)s_chunk, pn);
        if (r) { printf("RPFLASH FAIL program %d at %lu\r\n", r, (unsigned long)offs); RPFlash_End(); return; }
        offs += n;
        got += n;
    }

    {
        uint32_t fcrc = 0;
        r = RPFlash_Crc(0, len, &fcrc);
        printf("crc host 0x%08lX rx 0x%08lX flash 0x%08lX (%d)\r\n",
               (unsigned long)crc, (unsigned long)run, (unsigned long)fcrc, r);
        RPFlash_End();
        if (!r && fcrc == crc && run == crc) printf("RPFLASH OK %lu bytes, RP restarted\r\n", (unsigned long)got);
        else printf("RPFLASH FAIL verify\r\n");
    }
}

/* 'X': replace the USB bootloader (flash 0x0000-0x7FFF) with an image received over the
 * console - tools/bootflash.py. The whole image is received and CRC-checked in RAM before
 * anything is erased; the app runs from RAM, so writing the boot area is safe. A power loss
 * during the ~0.1 s erase/program window would need a recovery flash (USB-UART on H3, INSTALL.md). */
static uint8_t s_bootimg[BOOT_SIZE] __attribute__((aligned(4)));

static void boot_flash_upload(void)
{
    uint8_t hdr[12];
    uint32_t len, crc, run = 0;

    printf("BLFLASH READY\r\n");
    if (uart_read(hdr, 12, 5000) || memcmp(hdr, "BLFW", 4)) { printf("BLFLASH FAIL no header\r\n"); return; }
    len = hdr[4] | (hdr[5] << 8) | (hdr[6] << 16) | ((uint32_t)hdr[7] << 24);
    crc = hdr[8] | (hdr[9] << 8) | (hdr[10] << 16) | ((uint32_t)hdr[11] << 24);
    if (len < 1024u || len > BOOT_SIZE) { printf("BLFLASH FAIL bad length %lu\r\n", (unsigned long)len); return; }
    for (uint32_t offs = 0; offs < len; )
    {
        uint32_t n = len - offs > 4096u ? 4096u : len - offs;
        printf("#K\r\n");
        if (uart_read(s_bootimg + offs, n, 3000)) { printf("BLFLASH FAIL rx timeout at %lu\r\n", (unsigned long)offs); return; }
        offs += n;
    }
    run = Crc32_Update(0, s_bootimg, len);
    if (run != crc) { printf("BLFLASH FAIL rx crc 0x%08lX != 0x%08lX (nothing written)\r\n", (unsigned long)run, (unsigned long)crc); return; }
    if ((s_bootimg[0] & 0x7Fu) != 0x6Fu) { printf("BLFLASH FAIL not a bootloader image (nothing written)\r\n"); return; }

    uint32_t page = (((*(volatile uint32_t *)FLASH_CFGR0_BASE) & (1u << 28)) != 0) ? 0x2000u : 0x1000u;
    uint32_t plen = (len + 255u) & ~255u;
    for (uint32_t i = len; i < plen; i++) s_bootimg[i] = 0xFF;

    __disable_irq();
    FLASH_Unlock_Fast();
    int bad = 0;
    for (uint32_t a = 0; a < plen; a += page)
        if (FLASH_ErasePage(BOOT_FLASH_ALIAS + a) != FLASH_COMPLETE) bad = 1;
    for (uint32_t a = 0; a < plen && !bad; a += 256u)
        FLASH_ProgramPage_Fast(BOOT_FLASH_ALIAS + a, (uint32_t *)(s_bootimg + a));
    FLASH_Lock_Fast();
    __enable_irq();

    uint32_t fcrc = Crc32_Update(0, (const uint8_t *)BOOT_FLASH_ALIAS, len);
    printf("crc host 0x%08lX flash 0x%08lX\r\n", (unsigned long)crc, (unsigned long)fcrc);
    if (!bad && fcrc == crc) printf("BLFLASH OK %lu bytes\r\n", (unsigned long)len);
    else printf("BLFLASH FAIL verify - do not reset: retry X; else reflash the bootloader over the H3 UART (INSTALL.md)\r\n");
}

/* ======================= web settings page protocol (tools/settings.html) =======================
 * Lines starting with '@' on the USB console (the one-key commands are unaffected):
 *   @hello                 -> @hi aif1 <firmware>
 *   @get                   -> @J {settings JSON}
 *   @m                     -> @M {meters JSON}       (page polls ~10x/s)
 *   @set <key> [i] [j] <v> -> @ok <rev> | @err <reason>
 *   @boot                  -> @ok, then the USB bootloader (update mode)
 * Replies go to the USB console only (not USART1), and wait for ring space instead of dropping. */
static void web_out(const char *s)
{
    if (SHM.magic != IPC_MAGIC) return;
    uint32_t h = SHM.con_tx_head % SHM_CON_TX_SIZE, t0 = Board_Millis();
    for (; *s; s++)
    {
        uint32_t nh = (h + 1u) % SHM_CON_TX_SIZE;
        while (nh == SHM.con_tx_tail % SHM_CON_TX_SIZE)
        {
            SHM.con_tx_head = h;                                  /* let the V5F send what is there */
            if (Board_Millis() - t0 > 200u) return;               /* nobody reading */
        }
        SHM.con_tx[h] = (uint8_t)*s;
        h = nh;
    }
    SHM.con_tx_head = h;
}

static char s_webbuf[2048];

static void web_cmd(char *line)
{
    char *tok[8];
    int nt = 0;
    if (!strncmp(line, "rx ", 3) || !strcmp(line, "rx"))    /* @rx <name>: receive stream ("" auto, "-" off); names have spaces */
    {
        Ui_WebRxWant(line[2] ? line + 3 : "");
        snprintf(s_webbuf, sizeof(s_webbuf), "@ok %lu\n", (unsigned long)Ui_WebRev());
        web_out(s_webbuf);
        return;
    }
    for (char *p = strtok(line, " \t"); p && nt < 8; p = strtok(0, " \t")) tok[nt++] = p;
    if (!nt) return;
    if (!strcmp(tok[0], "hello"))
    {
        snprintf(s_webbuf, sizeof(s_webbuf), "@hi aif1 %s\n", FW_VERSION);
        web_out(s_webbuf);
    }
    else if (!strcmp(tok[0], "get") || !strcmp(tok[0], "m"))
    {
        int n = tok[0][0] == 'g' ? Ui_WebGet(s_webbuf + 3, sizeof(s_webbuf) - 5)
                                 : Ui_WebMeters(s_webbuf + 3, sizeof(s_webbuf) - 5);
        if (n < 0) { web_out("@err overflow\n"); return; }
        s_webbuf[0] = '@'; s_webbuf[1] = tok[0][0] == 'g' ? 'J' : 'M'; s_webbuf[2] = ' ';
        s_webbuf[3 + n] = '\n'; s_webbuf[4 + n] = 0;
        web_out(s_webbuf);
    }
    else if (!strcmp(tok[0], "set") && nt >= 3)
    {
        int a[3], na = 0;
        for (int i = 2; i < nt && na < 3; i++) a[na++] = (int)strtoul(tok[i], 0, 0);   /* unsigned: IPv4 addresses need all 32 bits; "-5" still gives -5 */
        int r = Ui_WebSet(tok[1], na, a);
        if (r == 0) snprintf(s_webbuf, sizeof(s_webbuf), "@ok %lu\n", (unsigned long)Ui_WebRev());
        else snprintf(s_webbuf, sizeof(s_webbuf), "@err %s %s\n", r == -1 ? "key" : "args", tok[1]);
        web_out(s_webbuf);
    }
    else if (!strcmp(tok[0], "rxl"))                  /* @rxl -> @R {receivable streams JSON} */
    {
        int n = Ui_WebRxList(s_webbuf + 3, sizeof(s_webbuf) - 5);
        if (n < 0) { web_out("@err overflow\n"); return; }
        s_webbuf[0] = '@'; s_webbuf[1] = 'R'; s_webbuf[2] = ' ';
        s_webbuf[3 + n] = '\n'; s_webbuf[4 + n] = 0;
        web_out(s_webbuf);
    }
    else if (!strcmp(tok[0], "eq"))                   /* @eq -> @Q {parametric EQ JSON} */
    {
        int n = Peq_WebGet(s_webbuf + 3, sizeof(s_webbuf) - 5);
        if (n < 0) { web_out("@err overflow\n"); return; }
        s_webbuf[0] = '@'; s_webbuf[1] = 'Q'; s_webbuf[2] = ' ';
        s_webbuf[3 + n] = '\n'; s_webbuf[4 + n] = 0;
        web_out(s_webbuf);
    }
    else if (!strcmp(tok[0], "eqb") || !strcmp(tok[0], "eqc") || !strcmp(tok[0], "eqp"))
    {
        int r = Peq_WebCmd(nt, tok);
        if (r == 0) snprintf(s_webbuf, sizeof(s_webbuf), "@ok %lu\n", (unsigned long)Ui_WebRev());
        else snprintf(s_webbuf, sizeof(s_webbuf), "@err %s %s\n", r == -1 ? "cmd" : "args", tok[0]);
        web_out(s_webbuf);
    }
    else if (!strcmp(tok[0], "fx"))                   /* @fx -> @X {input effects JSON} */
    {
        int n = Fx_WebGet(s_webbuf + 3, sizeof(s_webbuf) - 5);
        if (n < 0) { web_out("@err overflow\n"); return; }
        s_webbuf[0] = '@'; s_webbuf[1] = 'X'; s_webbuf[2] = ' ';
        s_webbuf[3 + n] = '\n'; s_webbuf[4 + n] = 0;
        web_out(s_webbuf);
    }
    else if (!strcmp(tok[0], "fxs") || !strcmp(tok[0], "fxb"))
    {
        int r = Fx_WebCmd(nt, tok);
        if (r == 0) snprintf(s_webbuf, sizeof(s_webbuf), "@ok %lu\n", (unsigned long)Ui_WebRev());
        else snprintf(s_webbuf, sizeof(s_webbuf), "@err %s %s\n", r == -1 ? "cmd" : "args", tok[0]);
        web_out(s_webbuf);
    }
    else if (!strcmp(tok[0], "led") && nt >= 2)      /* @led <dither 0/1> [pause us]: LED stream test */
    {
        Led_SetDither((int)strtol(tok[1], 0, 0));
        if (nt >= 3) Led_SetPause((int)strtol(tok[2], 0, 0));
        uint32_t f0 = Led_FrameCount(), t0 = Board_Millis();
        while (Board_Millis() - t0 < 200u) { }
        snprintf(s_webbuf, sizeof(s_webbuf), "@ok led %lu frames/s\n", (unsigned long)(Led_FrameCount() - f0) * 5u);
        web_out(s_webbuf);
    }
    else if (!strcmp(tok[0], "boot"))
    {
        web_out("@ok\n");
        uint32_t t0 = Board_Millis();
        while (SHM.con_tx_tail != SHM.con_tx_head && Board_Millis() - t0 < 200u) { }   /* reply out first */
        App_EnterBootloader();
    }
    else web_out("@err cmd\n");
}

static void handle_cmd(int c)
{
    if (s_phantomPending)
    {
        int ch = s_phantomPending;
        s_phantomPending = 0;
        if (c == 'Y')
        {
            Board_Phantom(ch, 1);
            printf("Phantom %d ON (40 V boost enabled)\r\n", ch);
        }
        else
            printf("Phantom %d unchanged\r\n", ch);
        return;
    }

    switch (c)
    {
        case 'h': case '?': print_help(); break;
        case 's': print_status(); break;
        case 'r':
            Board_RP_Run(!Board_RP_IsRunning());
            printf("RP2354 %s\r\n", Board_RP_IsRunning() ? "RUN (PD2 high)" : "held in RESET (PD2 low)");
            break;
        case 'b':
        {
            int held = !GPIO_ReadOutputDataBit(RP_BOOTSEL_PORT, RP_BOOTSEL_PIN);
            Board_RP_Bootsel(!held);
            printf("BOOTSEL %s\r\n", held ? "released" : "held LOW - reset the RP (r, r) to enter BOOTSEL");
            break;
        }
        case '1': case '2': case '3': case '4': case '5': case '6':
        {
            int i = c - '1';
            Board_RelayToggle(i);
            printf("%s: FBC %s -> %s pulse\r\n", Board_RelayName(i),
                   Board_RelayLevel(i) ? "rising" : "falling",
                   Board_RelayLevel(i) ? "OUT1" : "OUT2");
            break;
        }
        case '7': case '8':
        {
            int ch = c - '6';
            if (Board_PhantomState(ch))
            {
                Board_Phantom(ch, 0);
                printf("Phantom %d OFF\r\n", ch);
            }
            else
            {
                s_phantomPending = ch;
                printf("Phantom %d: 48 V-class supply on the XLR input. Press Y to switch ON, any key to cancel\r\n", ch);
            }
            break;
        }
        case '0':
            Board_Phantom(1, 0);
            Board_Phantom(2, 0);
            printf("Phantom 1+2 OFF\r\n");
            break;
        case 'e':
            s_encMonitor = !s_encMonitor;
            printf("Encoder monitor %s\r\n", s_encMonitor ? "on" : "off");
            break;
        case 'w': swd_test(); break;
        case 'q': rp_stage_count(); break;
        case 'I':
        {
            /* I <req addr hex> <Enter> <request word hex> <Enter>: RP I2C mailbox
             * (g_i2c_res must follow g_i2c_req). Prints "I2C> <req> <res>". */
            uint32_t a[2] = { 0, 0 }, id = 0, res = 0, q = 1;
            int c2, r;
            for (int k = 0; k < 2; k++)
                while ((c2 = uart_getc_timeout(5000)) >= 0 && c2 != '\r' && c2 != '\n')
                {
                    if (c2 >= '0' && c2 <= '9') a[k] = (a[k] << 4) | (uint32_t)(c2 - '0');
                    else if ((c2 | 0x20) >= 'a' && (c2 | 0x20) <= 'f') a[k] = (a[k] << 4) | (uint32_t)((c2 | 0x20) - 'a' + 10);
                }
            r = RPSWD_Connect(&id);
            if (!r) r = RPSWD_MemWrite(a[0] + 4u, 0);
            if (!r) r = RPSWD_MemWrite(a[0], a[1]);
            for (int t = 0; !r && t < 100 && q; t++)
            {
                Delay_Ms(1);
                r = RPSWD_MemRead(a[0], &q);
            }
            if (!r) r = RPSWD_MemRead(a[0] + 4u, &res);
            printf("I2C> %08lX %08lX rc=%d%s\r\n", (unsigned long)a[1], (unsigned long)res, r, q ? " TIMEOUT" : "");
            break;
        }
        case 'W':
        {
            /* W <addr hex> <Enter> <value hex> <Enter>: write one word to RP memory over SWD */
            uint32_t a[2] = { 0, 0 }, id = 0, rb = 0;
            int c2, r;
            for (int k = 0; k < 2; k++)
                while ((c2 = uart_getc_timeout(20000)) >= 0 && c2 != '\r' && c2 != '\n')
                {
                    if (c2 >= '0' && c2 <= '9') a[k] = (a[k] << 4) | (uint32_t)(c2 - '0');
                    else if ((c2 | 0x20) >= 'a' && (c2 | 0x20) <= 'f') a[k] = (a[k] << 4) | (uint32_t)((c2 | 0x20) - 'a' + 10);
                }
            r = RPSWD_Connect(&id);
            if (!r) r = RPSWD_MemWrite(a[0], a[1]);
            if (!r) r = RPSWD_MemRead(a[0], &rb);
            printf("W 0x%08lX = 0x%08lX -> rc %d, readback 0x%08lX\r\n",
                   (unsigned long)a[0], (unsigned long)a[1], r, (unsigned long)rb);
            break;
        }
        case 'm':
        {
            uint32_t addr = 0, v = 0, id = 0;
            int c2, r;
            printf("RP memory address (hex, Enter): ");
            while ((c2 = uart_getc_timeout(20000)) >= 0 && c2 != '\r' && c2 != '\n')
            {
                if (c2 >= '0' && c2 <= '9') addr = (addr << 4) | (uint32_t)(c2 - '0');
                else if ((c2 | 0x20) >= 'a' && (c2 | 0x20) <= 'f') addr = (addr << 4) | (uint32_t)((c2 | 0x20) - 'a' + 10);
            }
            printf("0x%08lX\r\n", (unsigned long)addr);
            r = RPSWD_Connect(&id);
            if (r) { printf("SWD connect failed %d\r\n", r); break; }
            for (int i = 0; i < 32; i++)
            {
                r = RPSWD_MemRead(addr + 4u * (uint32_t)i, &v);
                printf("%s%08lX%s", (i % 8) ? " " : "  ", (unsigned long)v, (i % 8) == 7 ? "\r\n" : "");
                if (r) { printf(" (err %d)\r\n", r); break; }
            }
            break;
        }
        case 'd':
        {
            uint32_t addr = 0, pc = 0;
            int c2, r;
            printf("breakpoint address (hex, Enter): ");
            while ((c2 = uart_getc_timeout(20000)) >= 0 && c2 != '\r' && c2 != '\n')
            {
                if (c2 >= '0' && c2 <= '9') addr = (addr << 4) | (uint32_t)(c2 - '0');
                else if ((c2 | 0x20) >= 'a' && (c2 | 0x20) <= 'f') addr = (addr << 4) | (uint32_t)((c2 | 0x20) - 'a' + 10);
            }
            printf("0x%08lX\r\n", (unsigned long)addr);
            r = RPSWD_RunToBreakpoint(addr, 5000, &pc);
            if (r == 0) printf("BP: halted, PC=0x%08lX\r\n", (unsigned long)pc);
            else if (r == SWD_ERR_TIMEOUT)
            {
                uint32_t lr = 0, sp = 0, xpsr = 0, dh = 0;
                int hr = RPSWD_HaltCore0();
                int dr = RPSWD_MemRead(0xE000EDF0u, &dh);
                printf("halt rc %d, DHCSR 0x%08lX (rc %d)\r\n", hr, (unsigned long)dh, dr);
                RPSWD_ReadCoreReg(15, &pc);
                RPSWD_ReadCoreReg(14, &lr);
                RPSWD_ReadCoreReg(13, &sp);
                RPSWD_ReadCoreReg(16, &xpsr);
                printf("BP: not reached within 1 s; halted at PC=0x%08lX LR=0x%08lX SP=0x%08lX xPSR=0x%08lX\r\n",
                       (unsigned long)pc, (unsigned long)lr, (unsigned long)sp, (unsigned long)xpsr);
            }
            else printf("BP: SWD error %d (bus dead before the breakpoint?)\r\n", r);
            break;
        }
        case 'F': rp_flash_upload(); break;
        case 't':
        {
            const char *m = "hello\n";
            while (*m) RPLink_PutChar((uint8_t)*m++);
            printf("sent \"hello\" to RP UART\r\n");
            break;
        }
        case 'L':
        {
            static int pat;
            static const char *nm[7] = { "off", "red", "green", "blue", "white", "rainbow", "index (A red, B green, C blue, LED0 white, every 6th bright)" };
            pat = (pat + 1) % 7;
            Led_Pattern(pat);
            uint32_t f0 = Led_FrameCount();
            Delay_Ms(100);
            printf("WS2812: %s (dither stream %lu frames/s)\r\n", nm[pat], (unsigned long)(Led_FrameCount() - f0) * 10u);
            break;
        }
        case 'D':
        {
            static int pat = 4;
            static const char *nm[6] = { "red", "green", "blue", "white", "bars + red frame + red square at top",
                                         "geometry: edges top red / bottom green / left blue / right yellow, white square top-left" };
            pat = (pat + 1) % 6;
            Ui_Pause(1);
            Lcd_TestPattern(pat);
            printf("Display: %s\r\n", nm[pat]);
            break;
        }
        case 'l':                                    /* link test on/off (both directions, audio muted) */
            SHM.link_test = !SHM.link_test;
            RPLink_PutChar('L');
            RPLink_PutChar(SHM.link_test ? '1' : '0');
            printf("Link test %s (k = V5F counts, RP counts via m g_lt_stat)\r\n", SHM.link_test ? "ON" : "off");
            break;
        case 'E':                                    /* AES67 / network: E<text> Enter -> V5F (aes67.c) */
        {
            int c2, n = 0;
            while (n < 31 && (c2 = uart_getc_timeout(5000)) >= 0 && c2 != '\r' && c2 != '\n')
                SHM.net_cmd[n++] = (char)c2;
            SHM.net_cmd[n] = 0;
            SHM.net_cmd_seq++;
            break;
        }
        case 'Q':                                    /* Q<set><hp idx 2><hp slope><lp idx 2><lp slope> hex */
        {
            uint32_t v = 0;
            int c2, n = 0;
            while (n < 7 && (c2 = uart_getc_timeout(5000)) >= 0)
            {
                if (c2 >= '0' && c2 <= '9') v = (v << 4) | (uint32_t)(c2 - '0');
                else if ((c2 | 0x20) >= 'a' && (c2 | 0x20) <= 'f') v = (v << 4) | (uint32_t)((c2 | 0x20) - 'a' + 10);
                else continue;
                n++;
            }
            if (n == 7)
            {
                Ui_SetFilter((int)(v >> 24), (int)((v >> 16) & 0xFF), (int)((v >> 12) & 0xF), (int)((v >> 4) & 0xFF), (int)(v & 0xF));
                printf("filter set %lu: HP idx %lu slope %lu, LP idx %lu slope %lu\r\n", (unsigned long)(v >> 24),
                       (unsigned long)((v >> 16) & 0xFF), (unsigned long)((v >> 12) & 0xF), (unsigned long)((v >> 4) & 0xFF), (unsigned long)(v & 0xF));
            }
            break;
        }
        case 'a':
            printf("rate %lu, RTA seq %lu src %lu:", (unsigned long)SHM.sample_rate, (unsigned long)SHM.rta_seq,
                   (unsigned long)SHM.rta_src);
            for (int i = 0; i < 28; i++) printf(" %u", SHM.rta_level[i]);
            printf("\r\n");
            break;
        case 'k':
            if (SHM.magic != IPC_MAGIC) { printf("V5F: no IPC data (not running?)\r\n"); break; }
            printf("V5F alive %lu, TDM state %lu: RX frames %lu good %lu bad %lu overrun %lu | SAI B SR 0x%08lX SPI4 SR 0x%04lX\r\n",
                   (unsigned long)SHM.v5f_alive, (unsigned long)SHM.tdm_state, (unsigned long)SHM.tdm_rx_frames,
                   (unsigned long)SHM.tdm_rx_good, (unsigned long)SHM.tdm_rx_bad, (unsigned long)SHM.tdm_rx_overrun,
                   (unsigned long)SHM.tdm_sai_sr, (unsigned long)SHM.tdm_spi_sr);
            printf("  last RX frame:");
            for (int i = 0; i < 8; i++) printf(" %08lX", (unsigned long)SHM.tdm_last_rx[i]);
            printf("\r\n  USB state 0x%lX (1 cfg, 2 play, 4 rec, 8 console) out %lu in %lu fb 0x%08lX lead %ld resync play %lu rec %lu",
                   (unsigned long)SHM.usb_state, (unsigned long)SHM.usb_out_pkts, (unsigned long)SHM.usb_in_pkts,
                   (unsigned long)SHM.usb_fb, (long)SHM.usb_play_fill, (unsigned long)SHM.usb_play_resync,
                   (unsigned long)SHM.usb_cap_resync);
            printf("\r\n  last USB out:");
            for (int i = 0; i < 8; i++) printf(" %08lX", (unsigned long)SHM.usb_last_out[i]);
            printf("\r\n  first bad:  ");
            for (int i = 0; i < 8; i++) printf(" %08lX", (unsigned long)SHM.tdm_first_bad[i]);
            printf("\r\n");
            break;
        case 'B':
            App_EnterBootloader();
            break;
        case 'X': boot_flash_upload(); break;
        case 'U':
            Ui_Pause(0);
            printf("Display: UI page \"Inputs\"\r\n");
            break;
        case 'O':
        {
            static int o;
            static const char *nm[4] = { "landscape", "landscape 180", "portrait", "portrait 180" };
            o = (o + 1) % 4;
            Ui_Pause(1);
            Lcd_SetOrientation(o);
            Lcd_TestPattern(5);
            printf("Display: orientation %s, geometry pattern (U = back to the UI, landscape)\r\n", nm[o]);
            break;
        }
        case 'n':
        {
            static const char *nm[3] = { "MUTE", "input 1 (XLR mic preamp)", "input 2 (TRS Hi-Z)" };
            int sel = (Njw_GetSelect('A') + 1) % 3;
            Njw_Select('A', sel);
            Njw_Select('B', sel);
            printf("NJW1195: %s\r\n", nm[sel]);
            break;
        }
        case 'N':
        {
            /* N <hex word> <Enter>: raw 16-bit NJW1195 control word */
            uint32_t w = 0;
            int c2;
            while ((c2 = uart_getc_timeout(20000)) >= 0 && c2 != '\r' && c2 != '\n')
            {
                if (c2 >= '0' && c2 <= '9') w = (w << 4) | (uint32_t)(c2 - '0');
                else if ((c2 | 0x20) >= 'a' && (c2 | 0x20) <= 'f') w = (w << 4) | (uint32_t)((c2 | 0x20) - 'a' + 10);
            }
            Njw_Write((uint16_t)w);
            printf("NJW1195: wrote 0x%04X\r\n", (unsigned)(w & 0xFFFF));
            break;
        }
        case '+': case '-':
        {
            int v = Njw_GetVolume('A');
            if (v < -190) v = -190;
            v += (c == '+') ? 6 : -6;
            if (v > 63) v = 63;
            Njw_Volume('A', v);
            Njw_Volume('B', v);
            v = Njw_GetVolume('A');
            if (v < -190) printf("NJW1195: volume MUTE\r\n");
            else printf("NJW1195: volume %s%d.%d dB\r\n", v < 0 ? "-" : "+", (v < 0 ? -v : v) / 2, ((v < 0 ? -v : v) % 2) ? 5 : 0);
            break;
        }
        case '\r': case '\n': break;
        default: printf("? (h for help)\r\n"); break;
    }
}

/* Encoder A/B (PE13/PE14) on pin-change interrupts: every edge is decoded in the ISR, so no
 * step is lost while the main loop is busy (display redraws). Full-step table, this encoder
 * makes half a quadrature cycle (2 counts) per detent.
 * Steps are emitted when the encoder ARRIVES AT A DETENT (rest state = the state read at power-up
 * or its complement), not every 2 counts: counting "every 2" lost the first step after a change
 * of direction whenever the detents sat on odd counts (the leftover count cancelled it). Bounce at
 * a detent sums to 0 there and gives no step. */
static volatile int32_t s_enc_detents;
static uint8_t s_enc_rest;                           /* detent states: s_enc_rest and s_enc_rest ^ 3 */

void EXTI15_8_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void EXTI15_8_IRQHandler(void)
{
    static const int8_t tbl[16] = { 0,-1, 1, 0,  1, 0, 0,-1, -1, 0, 0, 1,  0, 1,-1, 0 };
    static uint8_t last = 0xFF;
    static int acc;
    EXTI_ClearITPendingBit(EXTI_Line13 | EXTI_Line14);
    uint8_t e = Board_EncoderRaw() & 3u;
    if (last == 0xFF) { last = e; return; }
    if (e != last)
    {
        acc += tbl[(last << 2) | e];
        last = e;
        if (e == s_enc_rest || e == (s_enc_rest ^ 3u))  /* at a detent: one step per 2 counts */
        {
            if (acc >= 2) s_enc_detents += acc / 2;      /* clockwise = + (direction verified on the board) */
            else if (acc <= -2) s_enc_detents -= (-acc) / 2;
            acc = 0;
        }
    }
}

static void encoder_irq_init(void)
{
    EXTI_InitTypeDef x = {0};
    s_enc_rest = Board_EncoderRaw() & 3u;              /* the knob rests in a detent at power-up */
    GPIO_EXTILineConfig(GPIO_PortSourceGPIOE, GPIO_PinSource13);
    GPIO_EXTILineConfig(GPIO_PortSourceGPIOE, GPIO_PinSource14);
    x.EXTI_Line = EXTI_Line13 | EXTI_Line14;
    x.EXTI_Mode = EXTI_Mode_Interrupt;
    x.EXTI_Trigger = EXTI_Trigger_Rising_Falling;
    x.EXTI_LineCmd = ENABLE;
    EXTI_Init(&x);
    NVIC_SetAllocateIRQ(EXTI15_8_IRQn, Core_ID_V3F);
    NVIC_EnableIRQ(EXTI15_8_IRQn);
}

static void poll_encoder(uint32_t now_ms)
{
    static int pos;
    static uint32_t last_ms;
    uint8_t e = Board_EncoderRaw();

    __disable_irq();
    int32_t d = s_enc_detents;
    s_enc_detents = 0;
    __enable_irq();
    if (d)
    {
        uint32_t dt = now_ms - last_ms;                         /* for acceleration (gain) */
        last_ms = now_ms;
        pos += d;
        Ui_Encoder((int)d, dt);
        if (s_encMonitor) printf("Encoder: %+ld (pos %d, dt %lu ms)\r\n", (long)d, pos, (unsigned long)dt);
    }
    /* switch (1 = released), 30 ms debounce. Short press = Ui_Button on release; held 600 ms =
     * Ui_Back right away (the release after it does nothing). */
    {
        static uint8_t sw_state = 4, sw_cand = 4, sw_long;
        static uint32_t sw_since, sw_down;
        if ((e & 4) != sw_cand) { sw_cand = e & 4; sw_since = now_ms; }
        else if (sw_cand != sw_state && (now_ms - sw_since) >= 30)
        {
            sw_state = sw_cand;
            if (s_encMonitor) printf("Encoder switch: %s\r\n", sw_state ? "released" : "PRESSED");
            if (!sw_state) { sw_down = now_ms; sw_long = 0; }
            else if (!sw_long) Ui_Button();
        }
        if (!sw_state && !sw_long && (now_ms - sw_down) >= 600)
        {
            sw_long = 1;
            Ui_Back();
        }
    }
}

int main(void)
{
    uint32_t ms = 0;
    int rpCol = 0;
    static char rpLine[160];

    SHM.magic = 0;             /* shared SRAM survives resets: invalid until the V5F initialises it */
    SystemInit();
    SystemAndCoreClockUpdate();
    Delay_Init();
    Board_SafeInit();          /* RP held in reset, phantom off, relays quiet */
    USART_Printf_Init(115200);
    RPLink_Init(115200);
    con_rx_init();
    /* Start the RP2354 right away (audio clocks, DAC/ADC, meter feed): it releases the DAC reset
     * first thing, so the DAC's output DC step happens close to power-up (RP2350.c, 2026-11-17).
     * 'r' still toggles it; rpflash.py restarts it on its own after flashing. */
    Board_RP_Run(1);

    printf("\r\n========================================\r\n");
    printf(" D-FACE (Audio Interface BIG) - V3F\r\n");
    printf(" Firmware     : %s\r\n", FW_VERSION);
    printf(" SystemClk    : %lu Hz\r\n", (unsigned long)SystemClock);
    printf(" V3F core clk : %lu Hz\r\n", (unsigned long)SystemCoreClock);
    print_reset_cause();
    printf("========================================\r\n");
    Njw_Init();
    printf(" NJW1195      : both channels input 1 (mic), 0 dB\r\n");
    Led_Init();
    Board_MillisInit(Led_TimerClockHz());  /* TIM6 on the same bus clock as TIM3 */
    printf(" WS2812       : TIM3 clock %lu Hz, all off\r\n", (unsigned long)Led_TimerClockHz());
    Lcd_Init();
    Ui_Init();
    encoder_irq_init();
    printf(" ST7789       : init done, UI page Inputs\r\n");
    printf(" RP2354       : started at boot (RUN high)\r\n");
    print_status();
    print_help();

#if WAKE_V5F
    NVIC_WakeUp_V5F(APP_V5F_ADDR);                /* bootflag.h */
#endif

    while (1)
    {
        for (int c; (c = con_getc()) >= 0; )
        {
            static char wl[160];
            static int wn = -1;                                   /* -1 = not in an '@' line */
            if (wn >= 0)
            {
                if (c == 10 || c == 13) { wl[wn] = 0; wn = -1; web_cmd(wl); }   /* LF / CR ends the line */
                else if (wn < (int)sizeof(wl) - 1) wl[wn++] = (char)c;
                continue;
            }
            if (c == '@') { wn = 0; continue; }
            handle_cmd(c);
        }

        /* RP control UART (only before the link handshake): echoed to the console as "RP> ..." */
        for (int c; (c = RPLink_GetChar()) >= 0; )
        {
            if (c == '\r') c = '\n';
            if (c == '\n')
            {
                if (rpCol == 0) continue;               /* collapse CR LF / empty lines */
                rpLine[rpCol] = 0;
                printf("RP> %s\r\n", rpLine);
                rpCol = 0;
            }
            else if (rpCol < (int)sizeof(rpLine) - 1) rpLine[rpCol++] = (char)c;
            else { rpLine[rpCol] = 0; printf("RP> %s\r\n", rpLine); rpCol = 0; }
        }

        /* Si5351 media-clock steering from the V5F (mclk.c): 'C' + 5 hex digits of the PLLA numerator */
        if (SHM.magic == IPC_MAGIC && SHM.si_ack != SHM.si_seq && SHM.tdm_state == TDM_RUNNING)
        {
            uint32_t seq = SHM.si_seq, b = SHM.si_b;
            static const char hx[] = "0123456789ABCDEF";
            RPLink_PutChar('C');
            for (int i = 16; i >= 0; i -= 4) RPLink_PutChar((uint8_t)hx[(b >> i) & 15]);
            SHM.si_ack = seq;
        }

        /* commands the V5F wants sent to the RP (this core is the only USART5 sender) */
        if (SHM.magic == IPC_MAGIC && SHM.rp_req_ack != SHM.rp_req_seq)
        {
            uint32_t seq = SHM.rp_req_seq;
            for (int i = 0; i < 7 && SHM.rp_req[i]; i++) RPLink_PutChar((uint8_t)SHM.rp_req[i]);
            SHM.rp_req_ack = seq;
        }

        ms = Board_Millis();                   /* real time (TIM6), independent of loop load */
        poll_encoder(ms);
        static uint32_t next_tick;
        if ((int32_t)(ms - next_tick) >= 0)
        {
            next_tick += 10u;
            if ((int32_t)(ms - next_tick) > 100) next_tick = ms + 10u;   /* after a long block */
            /* input meters from the V5F (RP -> MCU audio); the RP's #M lines stop after the link starts */
            static uint32_t mseq;
            if (SHM.magic == IPC_MAGIC && SHM.meter_seq != mseq)
            {
                mseq = SHM.meter_seq;
                Ui_FeedPeak(0, SHM.meter_peak[0]);
                Ui_FeedPeak(1, SHM.meter_peak[1]);
                Ui_FeedInRms(0, SHM.meter_in_ms[0]);                 /* level number on the display */
                Ui_FeedInRms(1, SHM.meter_in_ms[1]);
                Ui_FeedRms(0, SHM.meter_ms[0], SHM.meter_ms_lo[0]);   /* loopback Line 1/2 -> chain A VU */
                Ui_FeedRms(1, SHM.meter_ms[1], SHM.meter_ms_lo[1]);
            }
            Ui_Tick(ms);
        }
        Board_LedGreen((ms % 1000) < 100);   /* heartbeat */
    }
}
