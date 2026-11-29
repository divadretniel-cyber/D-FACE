/*
 * eth.c - CH32H417 Ethernet MAC + integrated 10/100 PHY, polled, enhanced descriptors with
 * IEEE 1588 hardware timestamps (see eth.h).
 *
 * The PHY link handling (polarity check, "link valid" check, ESD recovery, PHY_PARA_CFG at
 * link-up) follows WCH's MAC_RAW example (eth_driver_100M.c in the CH32H417 EVT package); WCH gives no documentation for those
 * PHY registers, so the sequence is kept as it is there.
 */
#include <string.h>
#include "debug.h"
#include "eth.h"
#include "systime.h"

#define PHY_ADDR      1
#define NRX           16
#define NTX           8
#define ROM_MAC_ADDR  0x1FFFF7E8u

typedef struct
{
    volatile uint32_t s0;          /* status / control, OWN */
    volatile uint32_t s1;          /* buffer sizes (+ RX control) */
    volatile uint32_t b1;          /* buffer 1 */
    volatile uint32_t b2;          /* next descriptor (chained) */
    volatile uint32_t w4, w5;
    volatile uint32_t ts_lo;       /* timestamp sub-seconds (bit 31 = sign) */
    volatile uint32_t ts_hi;       /* timestamp seconds */
} edesc_t;

static edesc_t s_rxd[NRX] __attribute__((aligned(32)));
static edesc_t s_txd[NTX] __attribute__((aligned(32)));
static uint8_t s_rxb[NRX][ETH_FRAME_MAX] __attribute__((aligned(4)));
static uint8_t s_txb[NTX][ETH_FRAME_MAX] __attribute__((aligned(4)));
static uint32_t s_txtag[NTX];
static uint32_t s_rxi, s_txi;

eth_stats_t g_eth_stats;

/* ---------------------------------------------------------------- PTP clock */
static uint32_t s_addend_nom;
static int32_t s_ppb;

static inline uint32_t sub_to_ns(uint32_t raw) { return (uint32_t)(((uint64_t)(raw & 0x7FFFFFFFu) * 1000000000ull) >> 31); }
static inline uint32_t ns_to_sub(uint32_t ns)  { return (uint32_t)(((uint64_t)ns << 31) / 1000000000ull); }

static void ptp_wait(uint32_t bit)
{
    for (uint32_t t = 0; (ETH->PTPTSCR & bit) && t < 1000000u; t++) { }
}

static void ptp_init(void)
{
    uint32_t hclk = HCLKClock;
    uint32_t stssi = (uint32_t)((((uint64_t)1u << 31) + hclk - 1u) / hclk);   /* >= 1 HCLK period */
    if (stssi < 1) stssi = 1;
    if (stssi > 255) stssi = 255;
    /* accumulator overflows every stssi * 2^-31 s on average: addend = 2^63 / (stssi * hclk) */
    s_addend_nom = (uint32_t)(((uint64_t)1u << 63) / ((uint64_t)stssi * hclk));
    ETH->PTPTSCR = 0;
    ETH->PTPSSIR = stssi;
    ETH->PTPTSAR = s_addend_nom;
    ETH->PTPTSCR = ETH_PTPTSCR_TSFCU | ETH_PTPTSCR_TSE;
    ETH->PTPTSCR |= ETH_PTPTSCR_TSARU;
    ptp_wait(ETH_PTPTSCR_TSARU);
    Eth_PtpSet(0, 0);
    s_ppb = 0;
}

void Eth_PtpNow(eth_ts_t *t)
{
    uint32_t h1, lo, h2;
    do { h1 = ETH->PTPTSHR; lo = ETH->PTPTSLR; h2 = ETH->PTPTSHR; } while (h1 != h2);
    t->sec = h2;
    t->ns = sub_to_ns(lo);
}

void Eth_PtpSet(uint32_t sec, uint32_t ns)
{
    ptp_wait(ETH_PTPTSCR_TSSTI | ETH_PTPTSCR_TSSTU);
    ETH->PTPTSHUR = sec;
    ETH->PTPTSLUR = ns_to_sub(ns);
    ETH->PTPTSCR |= ETH_PTPTSCR_TSSTI;
    ptp_wait(ETH_PTPTSCR_TSSTI);
}

void Eth_PtpStep(int64_t d)
{
    uint32_t neg = d < 0;
    uint64_t a = neg ? (uint64_t)(-d) : (uint64_t)d;
    ptp_wait(ETH_PTPTSCR_TSSTI | ETH_PTPTSCR_TSSTU);
    ETH->PTPTSHUR = (uint32_t)(a / 1000000000ull);
    ETH->PTPTSLUR = (neg ? 0x80000000u : 0u) | ns_to_sub((uint32_t)(a % 1000000000ull));
    ETH->PTPTSCR |= ETH_PTPTSCR_TSSTU;
    ptp_wait(ETH_PTPTSCR_TSSTU);
}

void Eth_PtpAdjFreq(int32_t ppb)
{
    if (ppb > 500000) ppb = 500000;
    if (ppb < -500000) ppb = -500000;
    s_ppb = ppb;
    int64_t a = (int64_t)s_addend_nom + ((int64_t)s_addend_nom * ppb) / 1000000000ll;
    ptp_wait(ETH_PTPTSCR_TSARU);
    ETH->PTPTSAR = (uint32_t)a;
    ETH->PTPTSCR |= ETH_PTPTSCR_TSARU;
}

int32_t Eth_PtpFreq(void) { return s_ppb; }

/* ---------------------------------------------------------------- descriptors */
static void rings_init(void)
{
    for (int i = 0; i < NRX; i++)
    {
        edesc_t *d = &s_rxd[i];
        memset((void *)d, 0, sizeof(*d));
        d->s1 = ETH_DMARxDesc_RCH | ETH_FRAME_MAX;
        d->b1 = (uint32_t)s_rxb[i];
        d->b2 = (uint32_t)&s_rxd[(i + 1) % NRX];
        d->s0 = ETH_DMARxDesc_OWN;
    }
    for (int i = 0; i < NTX; i++)
    {
        edesc_t *d = &s_txd[i];
        memset((void *)d, 0, sizeof(*d));
        d->s0 = ETH_DMATxDesc_TCH;
        d->b1 = (uint32_t)s_txb[i];
        d->b2 = (uint32_t)&s_txd[(i + 1) % NTX];
        s_txtag[i] = 0;
    }
    s_rxi = s_txi = 0;
    ETH->DMARDLAR = (uint32_t)&s_rxd[0];
    ETH->DMATDLAR = (uint32_t)&s_txd[0];
}

/* ---------------------------------------------------------------- PHY / link (after WCH) */
static uint8_t s_link;                 /* 0 down, 10/100 up */
static uint32_t s_t_phylink, s_t_linkproc, s_pn_time, s_valid_cnt;
static uint8_t s_pn_step, s_esd_cnt;
static uint32_t s_valid_resets, s_esd_resets, s_pn_flips;
static uint32_t s_para = 0xc2000;    /* WCH PHY_PARA_CFG value (ETH PHY block 0x4002A00C) */
static uint8_t s_burst;                /* test: broadcast frame every 10 ms while the link is up */
static uint32_t s_t_burst, s_burst_n;

static uint16_t phy_rd(uint16_t r) { return ETH_ReadPHYRegister(PHY_ADDR, r); }
static void phy_wr(uint16_t r, uint16_t v) { ETH_WritePHYRegister(PHY_ADDR, r, v); }

static void link_down(void)
{
    if (s_link) { g_eth_stats.link_changes++; printf("ETH: %lu ms link down (valid resets %lu, esd resets %lu), rx %lu good, MMC crc %lu align %lu, tx %lu\r\n", (unsigned long)Sys_Ms(), (unsigned long)s_valid_resets, (unsigned long)s_esd_resets, (unsigned long)g_eth_stats.rx_frames, (unsigned long)ETH->MMCRFCECR, (unsigned long)ETH->MMCRFAECR, (unsigned long)g_eth_stats.tx_frames); }
    s_link = 0;
    s_valid_cnt = 0;
}

static void link_up(void)
{
    /* WCH PHY_PARA_CFG: undocumented analog setting written at every link-up */
    for (int i = 0; i < 3; i++) (*((volatile uint32_t *)0x4002a00c)) = 0xfffff;
    (*((volatile uint32_t *)0x4002a00c)) = s_para;
    s_pn_step = 0;
    phy_wr(0x1F, PHY_REG_PAGE0);
    uint16_t st = phy_rd(PHY_STATUS);
    if (st & PHY_FULL_DUPLEX_MODE) ETH->MACCR |= ETH_Mode_FullDuplex; else ETH->MACCR &= ~ETH_Mode_FullDuplex;
    ETH->MACCR &= ~(3u << 14);
    ETH->MACCR |= (st & PHY_SPEED_100M_MODE) ? ETH_Speed_100M : ETH_Speed_10M;
    ETH_Start();
    s_link = (st & PHY_SPEED_100M_MODE) ? 100 : 10;
    g_eth_stats.link_changes++;
    printf("ETH: %lu ms link up, PHY status %04X ANLPAR %04X BSR %04X\r\n", (unsigned long)Sys_Ms(), st,
           phy_rd(PHY_ANLPAR), phy_rd(PHY_BSR));
}

static void phy_reset_keep(void)       /* PHY reset, restore BCR, report link down */
{
    uint16_t bcr = phy_rd(PHY_BCR);
    phy_wr(PHY_BCR, PHY_Reset);
    Delay_Us(100);
    phy_wr(PHY_BCR, bcr);
    link_down();
}

static void phy_link_check(void)       /* WCH ETH_PHYLink */
{
    uint16_t bsr = phy_rd(PHY_BSR), anlpar = phy_rd(PHY_ANLPAR), bcr = phy_rd(PHY_BCR);
    if (bsr & PHY_Linked_Status)
    {
        int up = !(bcr & PHY_AutoNegotiation) || anlpar == 0 || (bsr & PHY_AutoNego_Complete);
        if (up && !s_link) link_up();
    }
    else if (s_link) link_down();
    phy_wr(0x1F, PHY_REG_PAGE0);
    phy_rd(PHY_INTERRUPT_IND);
}

static void phy_check_pn(uint32_t now, uint32_t t)   /* WCH WCHNET_CheckPHYPN: P/N polarity */
{
    if (s_pn_step && !Sys_Due(now, s_pn_time)) return;
    phy_wr(0x1F, PHY_REG_PAGE0);
    if (phy_rd(PHY_STATUS) & (1u << 4))
    {
        if (!s_pn_step) { s_pn_step = 1; s_pn_time = now + t; }
        else
        {
            s_pn_step = 0;
            if (t == 200 || (phy_rd(PHY_ANER) & 1u) == 0)
            { phy_wr(PHY_CONTROL1, phy_rd(PHY_CONTROL1) | 1u); s_pn_flips++; }
        }
    }
    else s_pn_step = 0;
}

static void link_process(uint32_t now)       /* WCH WCHNET_LinkProcessing, every 20 ms */
{
    if (!s_link)
    {
        uint16_t bcr = phy_rd(PHY_BCR);
        if (bcr & PHY_AutoNegotiation) phy_check_pn(now, 300);
        else if (!(bcr & (1u << 13))) phy_check_pn(now, 200);
        return;
    }
    if (phy_rd(PHY_BCR) & (1u << 13))         /* 100M: link-valid check (page 99 reg 0x1B bit 2) */
    {
        phy_wr(0x1F, 99);
        if (!(phy_rd(0x1B) & (1u << 2)))
        {
            if (++s_valid_cnt == 5) { s_valid_cnt = 0; s_valid_resets++; phy_reset_keep(); }
        }
        else s_valid_cnt = 0;
    }
    phy_wr(0x1F, 0x00);                       /* ESD exception: page 0 reg 0x14 non-zero 6 times */
    if (phy_rd(0x14))
    {
        if (++s_esd_cnt == 6) { s_esd_cnt = 0; s_esd_resets++; phy_reset_keep(); }
    }
    else s_esd_cnt = 0;
}

static void phy_led_init(void)                /* PF0 = link (green), PF2 = activity (yellow) */
{
    GPIO_InitTypeDef g = {0};
    RCC_HB2PeriphClockCmd(RCC_HB2Periph_AFIO | RCC_HB2Periph_GPIOF, ENABLE);
    GPIO_PinAFConfig(GPIOF, GPIO_PinSource0, GPIO_AF10);
    GPIO_PinAFConfig(GPIOF, GPIO_PinSource2, GPIO_AF10);
    g.GPIO_Pin = GPIO_Pin_0 | GPIO_Pin_2;
    g.GPIO_Speed = GPIO_Speed_Very_High;
    g.GPIO_Mode = GPIO_Mode_AF_PP;
    GPIO_Init(GPIOF, &g);
    phy_wr(0x1F, PHY_REG_PAGE7);
    phy_wr(PHY_INTERRUPT_MASK, phy_rd(PHY_INTERRUPT_MASK) | (1u << 9));
    phy_wr(0x1F, PHY_REG_PAGE0);
}

/* ---------------------------------------------------------------- init */
void Eth_GetMac(uint8_t mac[6])
{
    const uint8_t *p = (const uint8_t *)(ROM_MAC_ADDR + 5);
    for (int i = 0; i < 6; i++) mac[i] = *p--;
}

void Eth_Init(const uint8_t mac[6])
{
    RCC->CTLR |= 1u << 26;                                  /* ETH PLL (WCH ETH_SetClock) */
    for (uint32_t t = 0; !(RCC->CTLR & (1u << 27)) && t < 10000000u; t++) { }
    RCC->HBPCENR |= RCC_HBPeriph_ETH;
    ETH->MACPHYCR &= ~(1u << 30);                           /* PHY power-down off */
    ETH->MACPHYCR |= 1u << 31;                              /* PHY out of reset */

    ETH->DMABMR |= ETH_DMABMR_SR;
    for (int t = 0; (ETH->DMABMR & ETH_DMABMR_SR) && t < 10000; t++) Delay_Us(10);
    ETH->DMABMR = ETH_DMABMR_EDE;                           /* enhanced (32-byte) descriptors */

    ETH->MACMIIAR = ETH_MACMIIAR_CR_Div42;
    ETH->MACCR = 0;                                         /* watchdog/jabber on, no checksum offload, no CRC strip */
    ETH->MACFFR = ETH_MACFFR_PAM;                           /* own unicast + broadcast + all multicast */
    ETH->MACHTHR = 0;
    ETH->MACHTLR = 0;
    ETH->MACFCR = 0;
    ETH->MACVLANTR = 0;
    ETH->DMAOMR = ETH_TransmitStoreForward_Enable | ETH_ForwardErrorFrames_Enable |
                  ETH_ForwardUndersizedGoodFrames_Enable | ETH_DropTCPIPChecksumErrorFrame_Enable;
    phy_wr(PHY_BCR, phy_rd(PHY_BCR) | PHY_Reset);

    ETH->MACA0HR = (uint32_t)((mac[5] << 8) | mac[4]);
    ETH->MACA0LR = (uint32_t)(mac[0] | (mac[1] << 8) | (mac[2] << 16) | ((uint32_t)mac[3] << 24));
    ETH->MMCTIMR = ETH_MMCTIMR_TGFM;
    ETH->MMCRIMR = ETH_MMCRIMR_RGUFM | ETH_MMCRIMR_RFCEM;

    phy_led_init();
    rings_init();
    ptp_init();
    s_link = 0;
    uint32_t now = Sys_Ms();
    s_t_phylink = now + 50;
    s_t_linkproc = now + 20;
}

int Eth_LinkUp(void) { return s_link; }

/* ---------------------------------------------------------------- TX */
static void tx_collect(uint32_t i)
{
    edesc_t *d = &s_txd[i];
    if (!s_txtag[i] || (d->s0 & ETH_DMATxDesc_OWN)) return;
    if (d->s0 & ETH_DMATxDesc_TTSS)
    {
        eth_ts_t ts = { d->ts_hi, sub_to_ns(d->ts_lo) };
        g_eth_stats.tx_ts++;
        uint32_t tag = s_txtag[i];
        s_txtag[i] = 0;
        Net_TxTimestamp(tag, &ts);
    }
    else s_txtag[i] = 0;
}

uint8_t *Eth_TxBuf(void)
{
    edesc_t *d = &s_txd[s_txi];
    if (d->s0 & ETH_DMATxDesc_OWN) { g_eth_stats.tx_full++; return 0; }
    tx_collect(s_txi);
    return s_txb[s_txi];
}

void Eth_TxSend(uint16_t len, uint32_t tag)
{
    edesc_t *d = &s_txd[s_txi];
    if (!s_link) return;
    d->s1 = len & 0x1FFFu;
    d->b1 = (uint32_t)s_txb[s_txi];
    d->b2 = (uint32_t)&s_txd[(s_txi + 1) % NTX];
    s_txtag[s_txi] = tag;
    uint32_t c = ETH_DMATxDesc_TCH | ETH_DMATxDesc_FS | ETH_DMATxDesc_LS | (tag ? ETH_DMATxDesc_TTSE : 0u);
    d->s0 = c;
    __asm volatile("fence" ::: "memory");
    d->s0 = c | ETH_DMATxDesc_OWN;
    __asm volatile("fence" ::: "memory");
    ETH->DMASR = ETH_DMASR_TBUS;
    ETH->DMATPDR = 0;
    s_txi = (s_txi + 1) % NTX;
    g_eth_stats.tx_frames++;
}

/* ---------------------------------------------------------------- poll */
void Eth_Poll(void)
{
    uint32_t now = Sys_Ms();
    if (Sys_Due(now, s_t_phylink)) { s_t_phylink = now + 50; phy_link_check(); }
    if (Sys_Due(now, s_t_linkproc)) { s_t_linkproc = now + 20; link_process(now); }
    if (s_burst && s_link && Sys_Due(now, s_t_burst))
    {
        s_t_burst = now + 10;
        uint8_t *f = Eth_TxBuf();
        if (f)
        {
            memset(f, 0xFF, 6);
            Eth_GetMac(f + 6);
            f[12] = 0x88; f[13] = 0xB5;                     /* local experimental ethertype */
            memset(f + 14, 0, 46);
            f[14] = (uint8_t)(s_burst_n >> 24); f[15] = (uint8_t)(s_burst_n >> 16);
            f[16] = (uint8_t)(s_burst_n >> 8); f[17] = (uint8_t)s_burst_n;
            f[18] = s_link;
            s_burst_n++;
            Eth_TxSend(60, 0);
        }
    }

    for (int n = 0; n < NRX && !(s_rxd[s_rxi].s0 & ETH_DMARxDesc_OWN); n++)
    {
        edesc_t *d = &s_rxd[s_rxi];
        uint32_t s0 = d->s0;
        if ((s0 & (ETH_DMARxDesc_FS | ETH_DMARxDesc_LS)) == (ETH_DMARxDesc_FS | ETH_DMARxDesc_LS) &&
            !(s0 & ETH_DMARxDesc_ES))
        {
            uint32_t len = (s0 & ETH_DMARxDesc_FL) >> 16;
            eth_ts_t ts = { d->ts_hi, sub_to_ns(d->ts_lo) };
            g_eth_stats.rx_frames++;
            g_eth_stats.rx_bytes += len;
            if (len > 4 && len <= ETH_FRAME_MAX) Net_Rx(s_rxb[s_rxi], len - 4u, &ts);   /* minus FCS */
        }
        else g_eth_stats.rx_errors++;
        d->s1 = ETH_DMARxDesc_RCH | ETH_FRAME_MAX;
        d->b1 = (uint32_t)s_rxb[s_rxi];
        d->b2 = (uint32_t)&s_rxd[(s_rxi + 1) % NRX];
        __asm volatile("fence" ::: "memory");
        d->s0 = ETH_DMARxDesc_OWN;
        s_rxi = (s_rxi + 1) % NRX;
    }
    if (ETH->DMASR & ETH_DMASR_RBUS)
    {
        ETH->DMASR = ETH_DMASR_RBUS;
        ETH->DMARPDR = 0;
        g_eth_stats.rbu++;
    }
    for (uint32_t i = 0; i < NTX; i++) tx_collect(i);
}

/* PHY diagnostics (console Ex<n>): 0 = advertise 10/100 + restart AN, 1 = advertise 100 only,
 * 2 = PHY power-down 3 s then 0 (the partner sees a real link loss), 3 = force 100M full duplex,
 * 4 = test burst on/off (broadcast EtherType 0x88B5 every 10 ms).
 * Written while 100M did not come up on the direct cable to a PC (fixed 2026-11-29 by turning off EEE / Green
 * Ethernet / flow control on the PC's NIC); 0 and 2 remain useful to re-test link negotiation. */
void Eth_PhyCmd(int mode)
{
    phy_wr(0x1F, PHY_REG_PAGE0);
    if (mode == 2)
    {
        phy_wr(PHY_BCR, PHY_Powerdown);
        link_down();
        Delay_Ms(3000);
        mode = 0;
    }
    if (mode == 4) { s_burst = !s_burst; printf("ETH: test burst %s\r\n", s_burst ? "on" : "off"); return; }
    if (mode == 3) phy_wr(PHY_BCR, PHY_FULLDUPLEX_100M);
    else
    {
        phy_wr(PHY_ANAR, mode == 1 ? 0x0181 : 0x01E1);
        phy_wr(PHY_BCR, PHY_AutoNegotiation | PHY_Restart_AutoNegotiation | PHY_FULLDUPLEX_100M);
    }
    link_down();
    printf("ETH: PHY mode %d, BCR %04X ANAR %04X\r\n", mode, phy_rd(PHY_BCR), phy_rd(PHY_ANAR));
}

void Eth_SetPara(uint32_t v)
{
    s_para = v;
    for (int i = 0; i < 3; i++) (*((volatile uint32_t *)0x4002a00c)) = 0xfffff;
    (*((volatile uint32_t *)0x4002a00c)) = s_para;
    printf("ETH: PHY para %05lX, reads %08lX\r\n", (unsigned long)v, (unsigned long)(*((volatile uint32_t *)0x4002a00c)));
}

void Eth_PrintStatus(void)
{
    eth_ts_t t;
    Eth_PtpNow(&t);
    printf("ETH link %u, rx %lu (err %lu, rbu %lu), tx %lu (full %lu, ts %lu), link changes %lu\r\n",
           s_link, (unsigned long)g_eth_stats.rx_frames, (unsigned long)g_eth_stats.rx_errors,
           (unsigned long)g_eth_stats.rbu, (unsigned long)g_eth_stats.tx_frames,
           (unsigned long)g_eth_stats.tx_full, (unsigned long)g_eth_stats.tx_ts,
           (unsigned long)g_eth_stats.link_changes);
    phy_wr(0x1F, PHY_REG_PAGE0);
    printf("    resets: link-valid %lu, ESD %lu, P/N flips %lu\r\n", (unsigned long)s_valid_resets,
           (unsigned long)s_esd_resets, (unsigned long)s_pn_flips);
    phy_wr(0x1F, PHY_REG_PAGE0);
    printf("    PHY BCR %04X BSR %04X ANAR %04X ANLPAR %04X ANER %04X STATUS %04X CTRL1 %04X\r\n",
           phy_rd(PHY_BCR), phy_rd(PHY_BSR), phy_rd(PHY_ANAR), phy_rd(PHY_ANLPAR), phy_rd(PHY_ANER),
           phy_rd(PHY_STATUS), phy_rd(PHY_CONTROL1));
    printf("    DMASR %08lX MACCR %08lX MMC rx good %lu crc %lu, PTP %lu.%09lu freq %ld ppb (addend %08lX)\r\n",
           (unsigned long)ETH->DMASR, (unsigned long)ETH->MACCR, (unsigned long)ETH->MMCRGUFCR,
           (unsigned long)ETH->MMCRFCECR,
           (unsigned long)t.sec, (unsigned long)t.ns, (long)s_ppb, (unsigned long)ETH->PTPTSAR);
}
