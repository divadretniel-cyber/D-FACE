/*
 * V5F main - final board "Audio Interface BIG": audio core.
 * Woken by the V3F at boot (after it has started the RP2354). V3F owns the clocks, VIO18,
 * the console UART and the UI; V5F runs the TDM link to the RP and USB (audio + console).
 * Status for the V3F goes through the shared IPC area (V3F/User/ipc_shared.h).
 * No SystemInit() here: the V3F boot core set up the clocks.
 */
#include <string.h>
#include "debug.h"
#include "tdm_link.h"
#include "usb_dev.h"
#include "rta.h"
#include "loud.h"
#include "systime.h"
#include "net.h"
#include "ptp.h"
#include "mclk.h"
#include "aes67.h"
#include "mdns.h"
#include "nmos.h"
#include "ravc.h"
#include "../../V3F/User/ipc_shared.h"

/* main-loop load: passes per second and the longest pass (0.1 ms ticks) */
static uint32_t s_loops, s_loops_ps, s_gap_max, s_gap_max_ps;

static void net_console(void)
{
    static uint32_t seq;
    if (SHM.net_cmd_seq == seq) return;
    seq = SHM.net_cmd_seq;
    char c[32];
    for (int i = 0; i < 31; i++) c[i] = SHM.net_cmd[i];
    c[31] = 0;
    if (!c[0])
    {
        printf("V5F loop %lu passes/s, longest %lu.%lu ms\r\n", (unsigned long)s_loops_ps,
               (unsigned long)(s_gap_max_ps / 10u), (unsigned long)(s_gap_max_ps % 10u));
        printf("V5F clocks: SystemClock %lu HCLK %lu core %lu; audio source %lu (0 ask, 1 USB, 2 AES67), USB state %lx\r\n",
               (unsigned long)SystemClock, (unsigned long)HCLKClock, (unsigned long)SystemCoreClock,
               (unsigned long)SHM.audio_src, (unsigned long)SHM.usb_state);
        Eth_PrintStatus();
        Net_PrintStatus();
        Ptp_PrintStatus();
        Mclk_PrintStatus();
        Aes67_PrintStatus();
    }
    else Aes67_Command(c);
}

/* address settings from the V3F (SHM.net_st_*): the first values at once, later changes when
 * they have been stable for 1 s (the web page sends address, mask, gateway and mode one by one) */
static void net_addr_config(void)
{
    static uint32_t k[4], t_apply;
    static uint8_t pending, applied;
    uint32_t c[4] = { SHM.net_st_mode, SHM.net_st_ip, SHM.net_st_mask, SHM.net_st_gw };
    if (c[0] == 0) return;                          /* not published yet */
    uint32_t now = Sys_Ms();
    if (memcmp(c, k, sizeof(c)))
    {
        memcpy(k, c, sizeof(c));
        pending = 1;
        t_apply = now + (applied ? 1000u : 0u);
    }
    if (pending && Sys_Due(now, t_apply))
    {
        pending = 0;
        applied = 1;
        Net_SetAddrConfig(k[0] == 2 ? k[1] : 0, k[2], k[3]);
    }
}

int main(void)
{
    SystemAndCoreClockUpdate();
    Delay_Init();

    memset((void *)&SHM, 0, sizeof(SHM));
    SHM.magic = IPC_MAGIC;
    SHM.sample_rate = 48000u;       /* the RP boots at 48 kHz */

    Rta_Init();                     /* FFT tables (soft-float trig) while the RP boots */
    Loud_SetRate(48000u);           /* K-weighting for the loudness / correlation blocks */
    Delay_Ms(2500);                 /* RP boot: Si5351, XOSC, PLL, TDM clocks running */
    TdmLink_Start();
    Usb_Init();                     /* composite: UAC2 audio + CDC console */
    Sys_TimeInit();
    Net_Init();                     /* Ethernet + IPv4 (DHCP / link-local) */
    Ptp_Init();
    Mclk_Init();
    Aes67_Init();
    Mdns_Init();
    Nmos_Init();

    while (1)
    {
        /* The V3F clears SHM.magic at its boot. If the V3F restarted without this core
         * (e.g. after a V3F-only update), re-initialise the console rings and re-publish. */
        if (SHM.magic != IPC_MAGIC)
        {
            SHM.con_tx_head = SHM.con_tx_tail = 0;
            SHM.con_rx_head = SHM.con_rx_tail = 0;
            SHM.magic = IPC_MAGIC;
        }
        /* sample rate: USB mode = what the host set (SET_CUR), network mode = the Network Rate
         * setting (the USB function is console-only then) */
        uint32_t want = SHM.audio_src == AUDIO_SRC_AES67 ? (SHM.net_rate == 96000u ? 96000u : 48000u)
                                                         : Usb_RequestedRate();
        if (want != SHM.sample_rate && SHM.tdm_state == TDM_RUNNING)
        {
            Usb_SetRate(want);
            Rta_SetRate(want);
            Loud_SetRate(want);
            TdmLink_SetRate(want);                 /* stop link, RP 'F', restart (~0.3 s) */
            SHM.sample_rate = want;
        }
        static uint32_t lt;
        if (SHM.link_test != lt) { lt = SHM.link_test; TdmLink_TestFill(lt != 0); }
        TdmLink_Poll();
        Usb_Poll();
        Rta_Poll();                 /* one FFT step per pass */
        net_addr_config();
        Net_Poll();
        Ptp_Poll();
        Mclk_Poll();
        Aes67_Poll();
        Mdns_Poll();
        Ravc_Poll();
        net_console();
        SHM.v5f_alive++;
        {
            static uint32_t t_last, t_sec;
            uint32_t t = Sys_Ticks();
            if (t - t_last > s_gap_max) s_gap_max = t - t_last;
            if (t - t_last > 50u && t_last) printf("V5F: main loop stalled %lu.%lu ms\r\n", (unsigned long)((t - t_last) / 10u), (unsigned long)((t - t_last) % 10u));
            t_last = t;
            s_loops++;
            if (t - t_sec >= 10000u) { t_sec = t; s_loops_ps = s_loops; s_loops = 0; s_gap_max_ps = s_gap_max; s_gap_max = 0; }
        }
    }
}
