/*
 * USB bootloader for the V3F core - "Audio Interface BIG".
 *
 * Runs first after every reset (flash 0x0). Jumps straight to the V3F application at
 * APP_V3F_ADDR unless an update is wanted:
 *   - the application wrote BOOTFLAG_MAGIC to BOOTFLAG_ADDR and reset (GUI menu, console 'B'),
 *   - the encoder button is held at power-up (recovery),
 *   - there is no valid application (first instruction must be a JAL).
 * Update mode: USB-HS CDC virtual COM port (VID 1209 / PID A419), protocol below, used by
 * tools/usbflash.py. Writes the V3F and V5F application images to code flash and the RP2354
 * image over SWD (rp_swd.c, same flasher as the application's console 'F' command).
 * Pressing the encoder in update mode restarts (cancel).
 *
 * Frame (host -> device): 'U' 'P' cmd 0 len32 payload[len]
 * Reply (device -> host): 'u' 'p' cmd status len32 payload[len]
 *   0x01 HELLO                          -> "AIFBOOT1", page size, V3F addr/size, V5F addr/size
 *   0x02 ERASE   addr32 len32           flash pages (only inside the application areas)
 *   0x03 WRITE   addr32 data[n*256]     n*256 <= 4096, pages erased before
 *   0x04 CRC     addr32 len32           -> crc32 (zlib) of the flash contents
 *   0x05 RESET                          reply, then system reset (starts the application)
 *   0x10 RPBEGIN len32                  connect SWD, load stub, erase RP flash
 *   0x11 RPWRITE offs32 data[n*256]     n*256 <= 4096
 *   0x12 RPCRC   len32                  -> crc32 of RP flash 0..len
 *   0x13 RPEND                          release SWD, restart the RP
 * Status: 0 ok, 1 unknown command, 2 bad address/length, 3 flash error, 4 verify error, 5 RP error.
 */
#include <string.h>
#include "debug.h"
#include "board.h"
#include "front.h"
#include "rp_swd.h"
#include "bootflag.h"
#include "usbd.h"
#include "font_boot.h"

#define BOOT_VERSION "1.1"   /* 1.1 (2026-11-29): USB PID A419 (was B007), Selawik font */

enum { ST_OK = 0, ST_CMD = 1, ST_RANGE = 2, ST_FLASH = 3, ST_VERIFY = 4, ST_RP = 5 };

/* ======================= display ======================= */
#define COL_BG     0x0000
#define COL_TITLE  0xEF9E
#define COL_LABEL  0x8C94
#define COL_TRACK  0x18E4
#define COL_FILL   0x3DFF
#define COL_OK     0x1D6A
#define COL_ERR    0xEA87

static inline uint16_t blend565(uint16_t bg, uint16_t fg, unsigned a)
{
    if (a == 0) return bg;
    if (a >= 15) return fg;
    int br = (bg >> 11) & 0x1F, bgg = (bg >> 5) & 0x3F, bb = bg & 0x1F;
    int fr = (fg >> 11) & 0x1F, fgg = (fg >> 5) & 0x3F, fb = fg & 0x1F;
    return (uint16_t)(((br + ((fr - br) * (int)a) / 15) << 11) | ((bgg + ((fgg - bgg) * (int)a) / 15) << 5) |
                      (bb + ((fb - bb) * (int)a) / 15));
}

static const AA4Glyph *glyph(char c)
{
    const char *p = c ? strchr(font27.chars, c) : 0;
    if (!p) p = strchr(font27.chars, ' ');
    return p ? &font27.glyphs[p - font27.chars] : 0;
}

static int text_width(const char *s)
{
    int w = 0;
    for (; *s; s++) { const AA4Glyph *g = glyph(*s); if (g) w += g->advance; }
    return w;
}

static void draw_text(int x, int y, const char *s, uint16_t fg)
{
    static uint16_t cell[40 * 27];
    for (; *s; s++)
    {
        const AA4Glyph *g = glyph(*s);
        if (!g) continue;
        if (g->width && g->width * font27.height <= (int)(sizeof(cell) / 2))
        {
            const uint8_t *src = font27.bitmap + g->offset;
            int n = g->width * font27.height;
            for (int i = 0; i < n; i++)
            {
                uint8_t b = src[i >> 1];
                cell[i] = blend565(COL_BG, fg, (i & 1) ? (b & 0x0F) : (b >> 4));
            }
            Lcd_Blit(x, y, g->width, font27.height, cell);
        }
        x += g->advance;
    }
}

static void line(int y, const char *s, uint16_t col)        /* centered, clears its row */
{
    Lcd_Rect(0, y, LCD_W, font27.height, COL_BG);
    draw_text((LCD_W - text_width(s)) / 2, y, s, col);
}

#define BAR_X 30
#define BAR_Y 180
#define BAR_W 220
#define BAR_H 10
static int s_bar_px = -1;

static void progress(int pct)
{
    if (pct < 0) { Lcd_Rect(BAR_X, BAR_Y, BAR_W, BAR_H, COL_BG); s_bar_px = -1; return; }
    if (pct > 100) pct = 100;
    int px = BAR_W * pct / 100;
    if (s_bar_px < 0) { Lcd_Rect(BAR_X, BAR_Y, BAR_W, BAR_H, COL_TRACK); s_bar_px = 0; }
    if (px > s_bar_px) Lcd_Rect(BAR_X + s_bar_px, BAR_Y, px - s_bar_px, BAR_H, COL_FILL);
    else if (px < s_bar_px) Lcd_Rect(BAR_X + px, BAR_Y, s_bar_px - px, BAR_H, COL_TRACK);
    s_bar_px = px;
}

static void status_pct(const char *what, int pct)
{
    static char last[32];
    char buf[32];
    int n = 0;
    while (*what && n < 20) buf[n++] = *what++;
    buf[n++] = ' ';
    if (pct >= 100) buf[n++] = '1';
    if (pct >= 10) buf[n++] = (char)('0' + (pct / 10) % 10);
    buf[n++] = (char)('0' + pct % 10);
    buf[n++] = '%';
    buf[n] = 0;
    if (strcmp(buf, last)) { line(110, buf, COL_TITLE); strcpy(last, buf); }
    progress(pct);
}

/* ======================= flash ======================= */
static uint32_t s_page;                      /* erase page size: 4 KB or 8 KB (DBMODE) */

static int in_app_area(uint32_t a, uint32_t n)
{
    if (!n || a + n <= a) return 0;                         /* the settings page between them stays untouchable */
    return (a >= APP_V3F_ADDR && a + n <= APP_V3F_ADDR + APP_V3F_SIZE) ||
           (a >= APP_V5F_ADDR && a + n <= APP_V5F_ADDR + APP_V5F_SIZE);
}

static int app_valid(void)
{
    uint32_t w = *(volatile uint32_t *)(BOOT_FLASH_ALIAS + APP_V3F_ADDR);
    return (w & 0x7Fu) == 0x6Fu;             /* JAL = the startup's "j handle_reset" */
}

static int flash_erase(uint32_t a, uint32_t n)
{
    if (!in_app_area(a, n) || (a % s_page) || (n % s_page)) return ST_RANGE;
    FLASH_Unlock_Fast();
    for (uint32_t p = a; p < a + n; p += s_page)
        if (FLASH_ErasePage(BOOT_FLASH_ALIAS + p) != FLASH_COMPLETE) return ST_FLASH;
    return ST_OK;
}

static int flash_write(uint32_t a, const uint8_t *d, uint32_t n)
{
    if (!in_app_area(a, n) || (a % 256u) || (n % 256u) || n > 4096u) return ST_RANGE;
    FLASH_Unlock_Fast();
    for (uint32_t o = 0; o < n; o += 256u)
        FLASH_ProgramPage_Fast(BOOT_FLASH_ALIAS + a + o, (uint32_t *)(d + o));
    if (memcmp((const void *)(BOOT_FLASH_ALIAS + a), d, n)) return ST_VERIFY;
    return ST_OK;
}

/* ======================= protocol ======================= */
static uint32_t rd32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

static void reply(uint8_t cmd, uint8_t st, const uint8_t *pl, uint32_t n)
{
    uint8_t b[48];
    b[0] = 'u'; b[1] = 'p'; b[2] = cmd; b[3] = st;
    wr32(b + 4, n);
    if (n > sizeof(b) - 8) n = sizeof(b) - 8;
    if (n) memcpy(b + 8, pl, n);
    Usbd_Tx(b, 8 + n, 1000);
}

static uint32_t s_region_start, s_region_len, s_rp_len;
static int s_rp_open;

static void process(uint8_t cmd, const uint8_t *p, uint32_t n)
{
    uint8_t out[32];
    int st = ST_OK;
    uint32_t olen = 0;

    switch (cmd)
    {
        case 0x01:
            memcpy(out, "AIFBOOT1", 8);
            wr32(out + 8, s_page);
            wr32(out + 12, APP_V3F_ADDR); wr32(out + 16, APP_V3F_SIZE);
            wr32(out + 20, APP_V5F_ADDR); wr32(out + 24, APP_V5F_SIZE);
            olen = 28;
            line(110, "USB connected", COL_TITLE);
            break;
        case 0x02:
            if (n < 8) { st = ST_RANGE; break; }
            s_region_start = rd32(p);
            s_region_len = rd32(p + 4);
            line(110, "Erasing", COL_TITLE);
            progress(-1);
            st = flash_erase(s_region_start, s_region_len);
            break;
        case 0x03:
            if (n < 4 + 256) { st = ST_RANGE; break; }
            {
                uint32_t a = rd32(p);
                st = flash_write(a, p + 4, n - 4);
                if (st == ST_OK && s_region_len)
                    status_pct(a < APP_V5F_ADDR ? "Writing V3F" : "Writing V5F",
                               (int)((a + n - 4 - s_region_start) * 100u / s_region_len));
            }
            break;
        case 0x04:
            if (n < 8) { st = ST_RANGE; break; }
            {
                uint32_t a = rd32(p), len = rd32(p + 4);
                if (!len || a + len > 0x00100000u) { st = ST_RANGE; break; }
                line(110, "Verifying", COL_TITLE);
                wr32(out, Crc32_Update(0, (const uint8_t *)(BOOT_FLASH_ALIAS + a), len));
                olen = 4;
            }
            break;
        case 0x05:
            line(110, "Done - restarting", COL_OK);
            reply(cmd, ST_OK, 0, 0);
            Delay_Ms(100);
            NVIC_SystemReset();
            return;
        case 0x10:
            if (n < 4) { st = ST_RANGE; break; }
            s_rp_len = rd32(p);
            line(110, "Erasing RP2354", COL_TITLE);
            progress(-1);
            if (RPFlash_Begin()) { st = ST_RP; RPFlash_End(); break; }
            s_rp_open = 1;
            if (RPFlash_Erase(0, (s_rp_len + 4095u) & ~4095u)) st = ST_RP;
            break;
        case 0x11:
            if (!s_rp_open || n < 4 + 256 || ((n - 4) % 256u) || n - 4 > 4096u) { st = ST_RANGE; break; }
            {
                uint32_t o = rd32(p);
                if (RPFlash_Program(o, p + 4, n - 4)) st = ST_RP;
                else if (s_rp_len) status_pct("Writing RP2354", (int)((o + n - 4) * 100u / s_rp_len));
            }
            break;
        case 0x12:
            if (!s_rp_open || n < 4) { st = ST_RANGE; break; }
            {
                uint32_t crc = 0;
                line(110, "Verifying", COL_TITLE);
                if (RPFlash_Crc(0, rd32(p), &crc)) st = ST_RP;
                wr32(out, crc);
                olen = 4;
            }
            break;
        case 0x13:
            if (s_rp_open) RPFlash_End();
            s_rp_open = 0;
            line(110, "RP2354 Done", COL_OK);
            break;
        default:
            st = ST_CMD;
            break;
    }
    if (st != ST_OK) line(110, "Error", COL_ERR);
    reply(cmd, (uint8_t)st, out, olen);
}

static void poll_usb(void)
{
    uint32_t have = Usbd_RxLen();
    uint8_t *b = Usbd_RxBuf();
    if (have < 8) return;
    if (b[0] != 'U' || b[1] != 'P') { Usbd_RxDone(have); return; }     /* resync: drop junk */
    uint32_t n = rd32(b + 4);
    if (n > USBD_RX_SIZE - 8) { Usbd_RxDone(have); reply(b[2], ST_RANGE, 0, 0); return; }
    if (have < 8 + n) return;
    process(b[2], b + 8, n);
    Usbd_RxDone(8 + n);
}

/* ======================= start-up ======================= */
static int encoder_pressed(void)
{
    RCC_HB2PeriphClockCmd(RCC_HB2Periph_GPIOE, ENABLE);
    GPIO_InitTypeDef g = {0};
    g.GPIO_Pin = GPIO_Pin_15;
    g.GPIO_Mode = GPIO_Mode_IN_FLOATING;              /* 10k pull-up on the board */
    GPIO_Init(GPIOE, &g);
    Delay_Ms(2);
    int low = 0;
    for (int i = 0; i < 10; i++) { low += !GPIO_ReadInputDataBit(GPIOE, GPIO_Pin_15); Delay_Ms(1); }
    return low >= 8;
}

/* The jump must happen in MACHINE mode: WCH's startup ends with mret into main() in user
 * mode, and the application's startup writes machine CSRs (0xBC0 prefetch, 0x804, mtvec) -
 * from user mode that is an illegal instruction (seen: mcause 2 at the app's csrw 0xBC0).
 * So, like WCH's IAP example, jump from the software interrupt handler. The app's startup
 * re-initialises the interrupt controller state and ends with its own mret. */
void SW_Handler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void SW_Handler(void)
{
    __asm volatile("li a4, %0\n jr a4" :: "i"(APP_V3F_ADDR) : "a4");
    while (1) { }
}

static void jump_to_app(void)
{
    RCC_DeInit();                       /* the app's startup programs the PLL from scratch */
    NVIC_EnableIRQ(Software_IRQn);
    NVIC_SetPendingIRQ(Software_IRQn);
    while (1) { }
}

int main(void)
{
    uint32_t flag = BOOTFLAG;
    BOOTFLAG = 0;

    SystemInit();                       /* VIO18 -> 3.3 V first (encoder pin is in that domain) */
    SystemAndCoreClockUpdate();
    Delay_Init();

    int button = encoder_pressed();
    int valid = app_valid();
    if (flag != BOOTFLAG_MAGIC && !button && valid)
        jump_to_app();

    /* ---- update mode ---- */
    Board_SafeInit();
    USART_Printf_Init(115200);
    printf("\r\n=== USB bootloader %s: %s ===\r\n", BOOT_VERSION,
           flag == BOOTFLAG_MAGIC ? "update requested" : button ? "recovery (button)" : "no valid application");
    s_page = (((*(volatile uint32_t *)FLASH_CFGR0_BASE) & (1u << 28)) != 0) ? 0x2000u : 0x1000u;

    Lcd_Init();
    Lcd_SetOrientation(0);
    Lcd_Fill(COL_BG);
    line(14, "Firmware update", COL_TITLE);
    line(50, "Bootloader " BOOT_VERSION, COL_LABEL);
    line(110, "Connect USB-C to the PC", COL_TITLE);
    line(140, !valid ? "No valid app" : button ? "Recovery" : "Waiting for PC", COL_LABEL);
    line(208, "Press: cancel", COL_LABEL);

    Delay_Ms(3000);                     /* window for the WCH-Link to attach before PB8/PB9 become USB */
    Usbd_Init();

    int was_conf = 0, released = 0;
    uint32_t tick = 0;
    while (1)
    {
        Usbd_Poll();
        poll_usb();
        Delay_Us(10);
        if (++tick % 50000u == 0) Usbd_Debug();           /* about once per second */
        if (Usbd_Configured() != was_conf)
        {
            was_conf = Usbd_Configured();
            line(140, was_conf ? "USB connected" : "Waiting for PC", COL_LABEL);
        }
        /* encoder press = cancel (only after it was released once, so the recovery press doesn't count) */
        int pressed = !GPIO_ReadInputDataBit(GPIOE, GPIO_Pin_15);
        if (!pressed) released = 1;
        else if (released && valid)
        {
            Delay_Ms(30);
            if (!GPIO_ReadInputDataBit(GPIOE, GPIO_Pin_15))
            {
                /* reset only after release: a button still held at reset means "recovery" */
                line(140, "Done - restarting", COL_LABEL);
                while (!GPIO_ReadInputDataBit(GPIOE, GPIO_Pin_15)) { }
                Delay_Ms(50);
                Usbd_Deinit();
                NVIC_SystemReset();
            }
        }
    }
}
