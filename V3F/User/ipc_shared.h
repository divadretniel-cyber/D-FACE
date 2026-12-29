#ifndef IPC_SHARED_H
#define IPC_SHARED_H
/*
 * Data exchanged between the V3F core (UI, console, control) and the V5F core (audio:
 * TDM link to the RP, USB audio). Lives in the last 4 KB of the shared SRAM, which the V3F
 * linker script keeps out of its RAM region (and stack):
 *   0x2016F000 .. 0x2017EFFF  V5F RTA buffers (64 KB, rta.c; the V3F never touches them)
 *   0x2017F000 .. 0x2017FFEF  ipc_shared_t
 *   0x2017FFF0 .. 0x2017FFFF  bootloader flag (bootflag.h)
 * The shared SRAM has no data cache, both cores see the same memory. Each field has one
 * writer; readers only read.
 */
#include <stdint.h>

#define RTA_SHARED_ADDR   0x2016F000u
#define RTA_SHARED_SIZE   0x10000u
#define IPC_SHARED_ADDR   0x2017F000u
#define IPC_MAGIC         0x49504331u      /* "IPC1" */

enum { TDM_OFF = 0, TDM_STARTING, TDM_RUNNING, TDM_ERROR };

typedef struct
{
    volatile uint32_t magic;               /* V5F: IPC_MAGIC once initialised */
    volatile uint32_t v5f_alive;           /* V5F: increments in its main loop */

    /* TDM link (writer: V5F) */
    volatile uint32_t tdm_state;           /* TDM_* */
    volatile uint32_t tdm_rx_frames;       /* RP -> MCU frames received (SPI4) */
    volatile uint32_t tdm_rx_good;         /* words matching the test pattern */
    volatile uint32_t tdm_rx_bad;
    volatile uint32_t tdm_rx_overrun;      /* frames lost because the reader fell behind */
    volatile uint32_t tdm_tx_frames;       /* MCU -> RP frames sent (SAI B) */
    volatile uint32_t tdm_sai_sr;          /* last SAI B status (bit 0 OVRUDR) */
    volatile uint32_t tdm_spi_sr;          /* last SPI4 status */
    volatile uint32_t tdm_first_bad[8];    /* first frame with an error */
    volatile uint32_t tdm_last_rx[8];      /* most recent RP -> MCU frame */

    /* USB (writer: V5F) */
    volatile uint32_t usb_state;           /* bit0 configured, bit1 playback on, bit2 capture on, bit3 CDC open */
    volatile uint32_t usb_out_pkts, usb_in_pkts, usb_fb;     /* feedback value (Q16.16 samples/microframe) */
    volatile int32_t  usb_play_fill;       /* playback lead over the SAI DMA (frames) */
    volatile uint32_t usb_play_resync, usb_cap_resync;
    volatile uint32_t usb_last_out[8];     /* last playback frame received from the host */

    /* Level meters of the RP -> MCU audio (writer: V5F): peak |sample| (24 bit) per slot over
     * the last 20 ms; slot 0/1 = analog inputs 1/2, 2..7 = loopback. meter_seq++ per update. */
    volatile uint32_t meter_peak[8];
    volatile uint32_t meter_seq;

    /* USB console: V3F printf -> CDC (writer V3F: con_tx_head, reader V5F: con_tx_tail) and
     * CDC keys -> V3F console (writer V5F: con_rx_head, reader V3F: con_rx_tail). */
    volatile uint32_t con_tx_head, con_tx_tail, con_rx_head, con_rx_tail;
    volatile uint8_t  con_tx[2048];
    volatile uint8_t  con_rx[256];

    /* Commands for the RP control UART. The V3F is the ONLY sender on USART5; the V5F asks it
     * through this mailbox (link handshake S/G, rate switch F0/F1): the V5F writes rp_req and
     * then increments rp_req_seq; the V3F sends the string and sets rp_req_ack = rp_req_seq. */
    volatile uint32_t rp_req_seq, rp_req_ack;
    volatile char     rp_req[8];

    /* RTA (V5F rta.c): source chosen by the V3F (0 = USB playback 1/2, 1 = analog inputs 1/2);
     * 28 band levels / floating peaks 0..255 (= 0..1 of -60..0 dB), rta_seq++ per FFT block. */
    volatile uint32_t rta_src;
    volatile uint32_t rta_seq;
    volatile uint8_t  rta_level[28];
    volatile uint8_t  rta_peak[28];

    /* Link test (writer V3F, console 'L'): both ends send fixed patterns in all 8 slots and
     * check every received frame (V5F -> tdm_rx_good/bad, RP -> g_lt_stat). Audio is muted. */
    volatile uint32_t link_test;

    /* current sample rate of the whole audio path (writer V5F): 48000 or 96000 */
    volatile uint32_t sample_rate;

    /* mean square of loopback Line 1/2 over the same 20 ms as meter_peak (writer V5F, updated
     * before meter_seq++): mean of (sample >> 8)^2, full-scale square wave = 2^30. */
    volatile uint32_t meter_ms[2];
    /* same, of Line 1/2 lowpassed (2 x one-pole ~240 Hz -> -3 dB ~150 Hz): bass level for the VU */
    volatile uint32_t meter_ms_lo[2];
    /* ---- AES67 / network (2026-11-14) ---- */
    /* Si5351 media-clock steering (writer V5F mclk.c): PLLA numerator b (c = 10^6, nominal
     * 389440, ~28 ppb per step); si_seq++ per new value. The V3F sends 'C' + 5 hex digits to
     * the RP (only while tdm_state == TDM_RUNNING) and sets si_ack = si_seq. */
    volatile uint32_t si_b, si_seq, si_ack;
    /* audio source (writer V3F): 0 = not chosen yet (picker on the display), 1 = USB, 2 = AES67.
     * V5F feeds the DAC/AES outputs from USB playback or from the received AES67 stream. */
    volatile uint32_t audio_src;
    /* network status (writer V5F): NETF_* flags, address, PTP */
    volatile uint32_t net_flags;
    volatile uint32_t net_ip;
    volatile int32_t  ptp_offset_ns;
    volatile uint8_t  ptp_gm[8];
    volatile char     rx_name[32];         /* AES67 stream being received ("" = none) */
    volatile char     tx_name[32];         /* our AES67 stream */
    /* console command for the V5F network code (writer V3F, console 'E'): text + seq++ */
    volatile uint32_t net_cmd_seq;
    volatile char     net_cmd[32];
    /* sample rate in network-audio mode (writer V3F, Settings -> Network Rate): 48000 / 96000.
     * In USB mode the USB host chooses the rate (SET_CUR) as before. */
    volatile uint32_t net_rate;
    /* loudness / correlation (writer V5F loud.c, 2026-11-16), source = rta_src. Per 100 ms block
     * (loud_seq = number of finished blocks, block n at loud_blk[n % 16], written before seq++):
     * [0], [1] = K-weighted (BS.1770) mean square of L, R in 0.01 dB re full scale (-12000 =
     * silence), [2] = L/R correlation x 1000 (unweighted, 0 when both are silent), [3] = 0. */
    volatile uint32_t loud_seq;
    volatile int16_t  loud_blk[16][4];
    /* RTA with selectable resolution (2026-11-16; rta_level / rta_peak above are no longer
     * written): rta_nb (writer V3F) = 28 or 56 bands; rta_lv / rta_pk (writer V5F) = levels /
     * floating peaks 0..255 of the first rta_nb_done bands, rta_seq++ per spectrum as before. */
    volatile uint32_t rta_nb;
    volatile uint32_t rta_nb_done;
    volatile uint8_t  rta_lv[56];
    volatile uint8_t  rta_pk[56];
    /* RTA auto-gain (writer V3F, 2026-11-16): time constant in ms (0 = off) and headroom in dB
     * of the window top above the loudest band; applied by the V5F before rta_lv / rta_pk */
    volatile uint32_t rta_agc_ms;
    volatile uint32_t rta_head;
    /* analog inputs 1/2 (slots 0/1): mean square of the 24-bit samples over the same 20 ms as
     * meter_peak, relative to full scale (full-scale square wave = 1.0; writer V5F, updated
     * before meter_seq++; 2026-11-22, for the RMS level number on the display) */
    volatile float    meter_in_ms[2];
    /* IPv4 address settings (writer V3F, 2026-12-29): net_st_mode 0 = not published yet, 1 = automatic
     * (DHCP, 169.254/16 fallback), 2 = static net_st_ip / net_st_mask / net_st_gw (gw 0 = none).
     * The V5F applies a change once the values have been stable for 1 s (the web page sends them
     * one by one); the first values after boot at once. */
    volatile uint32_t net_st_mode, net_st_ip, net_st_mask, net_st_gw;
    /* current address (writer V5F, next to net_ip): NET_IP_* mode (0 none, 1 DHCP, 2 link-local,
     * 3 static) and netmask */
    volatile uint32_t net_ip_mode, net_mask;
    /* receive stream (writer V3F, saved setting, 2026-12-29): "" = automatic (first stream at the
     * rate), "-" = off, else the session name. The V3F rewrites it whenever rx_want_seq differs
     * from its own counter (the V5F clears SHM at its boot); the V5F applies each new seq. */
    volatile uint32_t rx_want_seq;
    volatile char     rx_want[32];
    /* streams the V5F can receive, SAP and RAVENNA (writer V5F, every 0.5 s; rxl_seq++ after each
     * update): flags bit 0 = being received */
    volatile uint32_t rxl_seq, rxl_n;
    volatile struct { char name[32]; uint8_t ch, rate_k, via, flags; } rxl[20];
} ipc_shared_t;

_Static_assert(sizeof(ipc_shared_t) <= 0xFF0u, "ipc_shared_t overlaps the boot flag");

enum { NETF_LINK = 1u, NETF_ADDR = 2u, NETF_PTP_SLAVE = 4u, NETF_PTP_MASTER = 8u, NETF_PTP_LOCKED = 16u,
       NETF_MCLK_LOCKED = 32u, NETF_RX_ACTIVE = 64u, NETF_TX_ON = 128u };
enum { AUDIO_SRC_NONE = 0u, AUDIO_SRC_USB = 1u, AUDIO_SRC_AES67 = 2u };

#define SHM_CON_TX_SIZE 2048u
#define SHM_CON_RX_SIZE 256u

#define SHM  (*(ipc_shared_t *)IPC_SHARED_ADDR)   /* not "IPC": that is the chip's IPC peripheral */

#endif
