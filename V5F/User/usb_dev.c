/*
 * usb_dev.c - USB-HS composite device on V5F: UAC2 audio + CDC console (see usb_dev.h).
 *
 * Audio clocking: the RP2354 (12.288 MHz from the Si5351) is the master clock; the TDM frame
 * rate is the device sample rate. USB is asynchronous:
 *   playback  EP1 OUT packets are written straight into the SAI TX DMA ring, a fixed lead
 *             (s_play_target frames) ahead of the DMA read position. EP3 feedback tells the host
 *             6.0 samples/microframe +/- a correction from the (filtered) lead, so the host
 *             follows the device clock and the lead stays put.
 *   capture   each EP2 IN packet carries the whole frames the SPI4 DMA has completed since
 *             the previous packet (normally 6, sometimes 5 or 7).
 * A USB sample (4-byte subslot, 24 bit left-aligned) is exactly a TDM slot word.
 * EP0 handling follows the bootloader (Boot/User/usbd.c) and the dev-board UAC2 code.
 */
#include <string.h>
#include "debug.h"
#include "ch32h417_usb.h"
#include "usb_dev.h"
#include "usb_desc.h"
#include "tdm_link.h"
#include "aes67.h"
#include "systime.h"
#include "../../V3F/User/ipc_shared.h"

#define EP0_SIZE      64
#define PLAY_MAX      (TDM_FRAMES - 12)
/* rate-dependent (Usb_SetRate): frames per microframe, playback lead (0.5 ms), feedback nominal */
static uint32_t s_rate = AUDIO_RATE, s_fpm = AUDIO_RATE / 8000u;
static volatile uint32_t s_rate_req = AUDIO_RATE;          /* last SET_CUR from the host */
static uint8_t s_clk_set;                                   /* SET_CUR data stage pending */
static int32_t s_play_target = 4 * (AUDIO_RATE / 8000u), s_play_min = AUDIO_RATE / 8000u + 2;
static uint32_t s_fb_nom = (AUDIO_RATE / 8000u) << 16;

#define UAC2_CUR      0x01
#define UAC2_RANGE    0x02
#define CS_SAM_FREQ   0x01
#define CS_CLK_VALID  0x02
#define CDC_SET_LINE_CODING  0x20
#define CDC_GET_LINE_CODING  0x21
#define CDC_SET_CTRL_LINE    0x22
#define CDC_SEND_BREAK       0x23

/* ---------------- buffers (DMA) ---------------- */
static __attribute__((aligned(4))) uint8_t s_ep0[EP0_SIZE];
static __attribute__((aligned(4))) uint8_t s_ep1[AUDIO_MAX_PKT];
static __attribute__((aligned(4))) uint8_t s_ep2[AUDIO_MAX_PKT];
static __attribute__((aligned(4))) uint8_t s_ep3[4];
static __attribute__((aligned(4))) uint8_t s_ep4[16];
static __attribute__((aligned(4))) uint8_t s_ep5rx[CDC_PKT_HS];
static __attribute__((aligned(4))) uint8_t s_ep5tx[CDC_PKT_HS];

/* ---------------- control state ---------------- */
static const uint8_t *s_desc;
static uint8_t  s_req_type, s_req_code, s_addr, s_config, s_hs;
/* personality: 0 = audio + console (1209:A417), 1 = console only (1209:A418, network-audio mode).
 * Usb_SetNetMode() requests a change; Usb_Poll detaches for 400 ms and re-enumerates. */
static volatile uint8_t s_cdc_only;
static uint8_t  s_mode_want, s_mode_state;
static uint32_t s_mode_t;
static uint16_t s_req_value, s_req_index, s_req_len;
static uint8_t  s_alt_out, s_alt_in;
static uint8_t  s_line_coding[7] = { 0x00, 0xC2, 0x01, 0x00, 0x00, 0x00, 0x08 };
static volatile uint8_t s_cdc_open, s_cdc_tx_busy, s_cdc_rx_paused;   /* paused: s_ep5rx not drained yet */
static volatile uint32_t s_cdc_rx_len, s_cdc_rx_off;

/* ---------------- audio state ---------------- */
static uint32_t s_play_w;                      /* next TX ring frame USB writes */
static int      s_play_started;
static int32_t  s_lead_avg;                    /* filtered lead, frames << 8 */
static uint32_t s_cap_r;                       /* next RX ring frame USB reads */
static uint32_t s_fb = (AUDIO_RATE / 8000u) << 16;

void USBHS_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));

/* ======================= audio data paths ======================= */
static uint32_t ring_diff(uint32_t a, uint32_t b) { return (a + TDM_FRAMES - b) % TDM_FRAMES; }

static void play_packet(uint32_t len)
{
    if (SHM.link_test || Aes67_Active()) return;   /* link test / AES67 playout own the TX ring */
    uint32_t *ring = TdmLink_TxRing();
    uint32_t r = TdmLink_TxReadFrame();
    uint32_t n = len / AUDIO_FRAME_BYTES;

    if (!s_play_started)
    {
        s_play_w = (r + s_play_target) % TDM_FRAMES;
        s_lead_avg = s_play_target << 8;
        s_play_started = 1;
    }
    uint32_t lead = ring_diff(s_play_w, r);
    if ((int32_t)lead < s_play_min || lead > PLAY_MAX)    /* under/overflow: jump back to the target lead */
    {
        s_play_w = (r + s_play_target) % TDM_FRAMES;
        s_lead_avg = s_play_target << 8;
        SHM.usb_play_resync++;
        lead = s_play_target;
    }
    for (uint32_t i = 0; i < n; i++)          /* USB channels 1:1 into the slots (routing: RP) */
    {
        memcpy(&ring[s_play_w * TDM_SLOTS], &s_ep1[i * AUDIO_FRAME_BYTES], AUDIO_FRAME_BYTES);
        s_play_w = (s_play_w + 1) % TDM_FRAMES;
    }
    /* feedback: P controller on the filtered lead (measured before this packet's frames) */
    s_lead_avg += ((int32_t)(lead << 8) - s_lead_avg) / 32;
    int32_t err = (s_play_target << 8) - s_lead_avg;                  /* frames << 8 */
    int32_t corr = err * 4;                                           /* Q16.16: 1 frame -> 1024 */
    if (corr > 2000) corr = 2000;                                     /* +/- 0.5 % */
    if (corr < -2000) corr = -2000;
    s_fb = (uint32_t)((int32_t)s_fb_nom + corr);
    if (n) memcpy((void *)SHM.usb_last_out, &s_ep1[(n - 1) * AUDIO_FRAME_BYTES], AUDIO_FRAME_BYTES);
    SHM.usb_play_fill = (int32_t)lead;
    SHM.usb_fb = s_fb;
    SHM.usb_out_pkts++;
}

static void play_silence(void)                 /* stream stopped: the RP gets zeros */
{
    if (SHM.link_test || Aes67_Active()) { s_play_started = 0; return; }   /* not ours */
    memset(TdmLink_TxRing(), 0, TDM_FRAMES * TDM_SLOTS * 4);
    s_play_started = 0;
}

static uint32_t cap_build_packet(void)
{
    const uint16_t *rx = TdmLink_RxRing();
    uint32_t w = TdmLink_RxWriteFrame();
    uint32_t avail = ring_diff(w, s_cap_r);
    if (avail > 2u * s_fpm + 4u)               /* lost track (start, stall): keep one microframe */
    {
        s_cap_r = (w + TDM_FRAMES - s_fpm) % TDM_FRAMES;
        avail = s_fpm;
        SHM.usb_cap_resync++;
    }
    uint32_t n = avail > s_fpm + 2u ? s_fpm + 2u : avail;
    uint32_t *out = (uint32_t *)s_ep2;
    for (uint32_t f = 0; f < n; f++)
    {
        const uint16_t *src = &rx[s_cap_r * TDM_SLOTS * 2];
        for (uint32_t s = 0; s < TDM_SLOTS; s++)
            *out++ = ((uint32_t)src[2 * s] << 16) | src[2 * s + 1];
        s_cap_r = (s_cap_r + 1) % TDM_FRAMES;
    }
    SHM.usb_in_pkts++;
    return n * AUDIO_FRAME_BYTES;
}

static void fb_store(void)
{
    s_ep3[0] = (uint8_t)s_fb; s_ep3[1] = (uint8_t)(s_fb >> 8);
    s_ep3[2] = (uint8_t)(s_fb >> 16); s_ep3[3] = (uint8_t)(s_fb >> 24);
}

static void stream_arm(uint8_t itf, uint8_t alt)
{
    if (itf == IF_AS_OUT)
    {
        s_alt_out = alt;
        if (alt)
        {
            s_play_started = 0;
            USBHSD->UEP1_RX_DMA = (uint32_t)s_ep1;
            USBHSD->UEP1_RX_CTRL = USBHS_UEP_R_RES_ACK;
            fb_store();
            USBHSD->UEP3_TX_LEN = 4;
            USBHSD->UEP3_TX_CTRL = USBHS_UEP_T_RES_ACK;
        }
        else
        {
            USBHSD->UEP1_RX_CTRL = USBHS_UEP_R_RES_NAK;
            USBHSD->UEP3_TX_CTRL = USBHS_UEP_T_RES_NAK;
            play_silence();
        }
    }
    else if (itf == IF_AS_IN)
    {
        s_alt_in = alt;
        if (alt)
        {
            s_cap_r = (TdmLink_RxWriteFrame() + TDM_FRAMES - 6) % TDM_FRAMES;
            USBHSD->UEP2_TX_LEN = (uint16_t)cap_build_packet();
            USBHSD->UEP2_TX_CTRL = USBHS_UEP_T_RES_ACK;
        }
        else
            USBHSD->UEP2_TX_CTRL = USBHS_UEP_T_RES_NAK;
    }
}

/* ======================= endpoints / controller ======================= */
static void endp_init(void)
{
    USBHSD->UEP_TX_EN = USBHS_UEP0_T_EN | USBHS_UEP2_T_EN | USBHS_UEP3_T_EN | USBHS_UEP4_T_EN | USBHS_UEP5_T_EN;
    USBHSD->UEP_RX_EN = USBHS_UEP0_R_EN | USBHS_UEP1_R_EN | USBHS_UEP5_R_EN;
    USBHSD->UEP_RX_ISO = USBHS_UEP1_R_ISO_EN;
    USBHSD->UEP_TX_ISO = USBHS_UEP2_T_ISO_EN | USBHS_UEP3_T_ISO_EN;
    USBHSD->UEP0_MAX_LEN = EP0_SIZE;
    USBHSD->UEP1_MAX_LEN = AUDIO_MAX_PKT;
    USBHSD->UEP2_MAX_LEN = AUDIO_MAX_PKT;
    USBHSD->UEP3_MAX_LEN = 4;
    USBHSD->UEP4_MAX_LEN = 16;
    USBHSD->UEP5_MAX_LEN = CDC_PKT_HS;
    USBHSD->UEP0_DMA = (uint32_t)s_ep0;
    USBHSD->UEP1_RX_DMA = (uint32_t)s_ep1;
    USBHSD->UEP2_TX_DMA = (uint32_t)s_ep2;
    USBHSD->UEP3_TX_DMA = (uint32_t)s_ep3;
    USBHSD->UEP4_TX_DMA = (uint32_t)s_ep4;
    USBHSD->UEP5_RX_DMA = (uint32_t)s_ep5rx;
    USBHSD->UEP5_TX_DMA = (uint32_t)s_ep5tx;
    USBHSD->UEP0_TX_LEN = 0;
    USBHSD->UEP0_TX_CTRL = USBHS_UEP_T_RES_NAK;
    USBHSD->UEP0_RX_CTRL = USBHS_UEP_R_RES_ACK;
    USBHSD->UEP1_RX_CTRL = USBHS_UEP_R_RES_NAK;
    USBHSD->UEP2_TX_LEN = 0;
    USBHSD->UEP2_TX_CTRL = USBHS_UEP_T_RES_NAK;
    USBHSD->UEP3_TX_LEN = 0;
    USBHSD->UEP3_TX_CTRL = USBHS_UEP_T_RES_NAK;
    USBHSD->UEP4_TX_LEN = 0;
    USBHSD->UEP4_TX_CTRL = USBHS_UEP_T_RES_NAK;
    USBHSD->UEP5_TX_LEN = 0;
    USBHSD->UEP5_TX_CTRL = USBHS_UEP_T_RES_NAK;
    USBHSD->UEP5_RX_CTRL = USBHS_UEP_R_RES_ACK;
    s_alt_out = s_alt_in = 0;
    s_cdc_tx_busy = 0;
    s_cdc_rx_paused = 0;
    s_cdc_rx_len = s_cdc_rx_off = 0;
}

static void rcc_init(void)
{
    if ((RCC->PLLCFGR & RCC_SYSPLL_SEL) != RCC_SYSPLL_USBHS)
    {
        RCC_USBHS_PLLCmd(DISABLE);
        RCC_USBHSPLLCLKConfig(RCC_USBHSPLLSource_HSE);
        RCC_USBHSPLLReferConfig(RCC_USBHSPLLRefer_25M);
        RCC_USBHSPLLClockSourceDivConfig(RCC_USBHSPLL_IN_Div1);
        RCC_USBHS_PLLCmd(ENABLE);
        while (!(RCC->CTLR & RCC_USBHS_PLLRDY)) { }
    }
    RCC_UTMIcmd(ENABLE);
    RCC_HBPeriphClockCmd(RCC_HBPeriph_USBHS, ENABLE);
}

void Usb_Init(void)
{
    UsbDesc_Init();
    RCC_HB2PeriphClockCmd(RCC_HB2Periph_AFIO | RCC_HB2Periph_GPIOB, ENABLE);
    GPIO_PinRemapConfig(GPIO_Remap_SWJ_Disable, ENABLE);         /* PB8/PB9: SDI debug -> USB */
    rcc_init();
    USBHSD->CONTROL = USBHS_UD_RST_LINK | USBHS_UD_PHY_SUSPENDM;
    USBHSD->INT_EN = USBHS_UDIE_BUS_RST | USBHS_UDIE_SUSPEND | USBHS_UDIE_BUS_SLEEP |
                     USBHS_UDIE_LPM_ACT | USBHS_UDIE_TRANSFER | USBHS_UDIE_LINK_RDY;
    endp_init();
    USBHSD->BASE_MODE = USBHS_UD_SPEED_HIGH;
    USBHSD->CONTROL = USBHS_UD_DEV_EN | USBHS_UD_DMA_EN | USBHS_UD_LPM_EN | USBHS_UD_PHY_SUSPENDM;
    NVIC_SetAllocateIRQ(USBHS_IRQn, Core_ID_V5F);
    NVIC_EnableIRQ(USBHS_IRQn);
}

/* ======================= control transfers ======================= */
static void ep0_send_desc(void)
{
    uint16_t len = s_req_len >= EP0_SIZE ? EP0_SIZE : s_req_len;
    memcpy(s_ep0, s_desc, len);
    s_desc += len;
    s_req_len -= len;
    USBHSD->UEP0_TX_LEN = len;
}

/* class request to the AudioControl clock sources; returns reply length, 0xFFFF = stall */
static uint16_t clock_request(void)
{
    uint8_t cs = (uint8_t)(s_req_value >> 8);
    if (!(s_req_type & USB_REQ_TYP_IN))
    {
        if (s_req_code != UAC2_CUR || cs != CS_SAM_FREQ) return 0xFFFF;
        s_clk_set = 1;                                                  /* SET_CUR rate: data stage */
        return 4;
    }
    if (s_req_code == UAC2_CUR && cs == CS_SAM_FREQ)
    {
        uint32_t r = s_rate_req;
        memcpy(s_ep0, &r, 4);
        return 4;
    }
    if (s_req_code == UAC2_CUR && cs == CS_CLK_VALID) { s_ep0[0] = 1; return 1; }
    if (s_req_code == UAC2_RANGE && cs == CS_SAM_FREQ)
    {
        static const uint32_t rates[2] = { 48000u, 96000u };      /* two discrete subranges */
        uint16_t n = 2;
        uint32_t z = 0;
        memcpy(s_ep0, &n, 2);
        for (int i = 0; i < 2; i++)
        {
            memcpy(s_ep0 + 2 + 12 * i, &rates[i], 4);
            memcpy(s_ep0 + 6 + 12 * i, &rates[i], 4);
            memcpy(s_ep0 + 10 + 12 * i, &z, 4);
        }
        return 26;
    }
    return 0xFFFF;
}

static void handle_setup(void)
{
    PUSB_SETUP_REQ r = (PUSB_SETUP_REQ)s_ep0;
    s_req_type = r->bRequestType;
    s_req_code = r->bRequest;
    s_req_value = r->wValue;
    s_req_index = r->wIndex;
    s_req_len = r->wLength;
    s_clk_set = 0;
    uint16_t len = 0;
    int err = 0;
    uint8_t itf = (uint8_t)s_req_index;

    if ((s_req_type & USB_REQ_TYP_MASK) == USB_REQ_TYP_CLASS)
    {
        if ((s_req_type & USB_REQ_RECIP_MASK) == USB_REQ_RECIP_INTERF && itf == IF_AC && s_hs && !s_cdc_only)
        {
            uint8_t ent = (uint8_t)(s_req_index >> 8);
            uint16_t n = (ent == ID_CLOCK_PLAY || ent == ID_CLOCK_CAP) ? clock_request() : 0xFFFF;
            if (n == 0xFFFF) err = 1; else len = n;
        }
        else if ((s_req_type & USB_REQ_RECIP_MASK) == USB_REQ_RECIP_INTERF &&
                 itf == ((s_hs && !s_cdc_only) ? IF_CDC_COMM : 0))
        {
            switch (s_req_code)
            {
                case CDC_GET_LINE_CODING: memcpy(s_ep0, s_line_coding, 7); len = 7; break;
                case CDC_SET_LINE_CODING: len = 7; break;
                case CDC_SET_CTRL_LINE: s_cdc_open = (s_req_value & 1) ? 1 : 0; break;
                case CDC_SEND_BREAK: break;
                default: err = 1; break;
            }
        }
        else err = 1;
        if (!err && (s_req_type & USB_REQ_TYP_IN) && s_req_len > len) s_req_len = len;
    }
    else if ((s_req_type & USB_REQ_TYP_MASK) == USB_REQ_TYP_STANDARD)
    {
        switch (s_req_code)
        {
            case USB_GET_DESCRIPTOR:
            {
                uint16_t dl = 0;
                switch ((uint8_t)(s_req_value >> 8))
                {
                    case USB_DESCR_TYP_DEVICE: s_desc = s_cdc_only ? DevDescrNet : DevDescr; dl = sizeof(DevDescr); break;
                    case USB_DESCR_TYP_CONFIG:
                        s_hs = (USBHSD->MIS_ST & USBHS_UDMS_HS_MOD) ? 1 : 0;
                        if (s_hs && s_cdc_only) { s_desc = CfgDescrNetHS; dl = CfgDescrNetHS_Len; }
                        else if (s_hs) { s_desc = CfgDescrHS; dl = CfgDescrHS_Len; }
                        else      { s_desc = CfgDescrFS; dl = CfgDescrFS_Len; }
                        break;
                    case USB_DESCR_TYP_STRING: s_desc = UsbDesc_String((uint8_t)s_req_value, &dl); if (!s_desc) err = 1; break;
                    case USB_DESCR_TYP_QUALIF: s_desc = QualDescr; dl = sizeof(QualDescr); break;
                    default: err = 1; break;          /* no other-speed config (audio is HS only) */
                }
                if (err) break;
                if (s_req_len > dl) s_req_len = dl;
                ep0_send_desc();
                USBHSD->UEP0_TX_CTRL = USBHS_UEP_T_TOG_DATA1 | USBHS_UEP_T_RES_ACK;
                return;
            }
            case USB_SET_ADDRESS: s_addr = (uint8_t)s_req_value; break;
            case USB_GET_CONFIGURATION: s_ep0[0] = s_config; if (s_req_len > 1) s_req_len = 1; break;
            case USB_SET_CONFIGURATION: s_config = (uint8_t)s_req_value; break;
            case USB_GET_INTERFACE:
                s_ep0[0] = (itf == IF_AS_OUT) ? s_alt_out : (itf == IF_AS_IN) ? s_alt_in : 0;
                if (s_req_len > 1) s_req_len = 1;
                break;
            case USB_SET_INTERFACE:
                if (s_hs && !s_cdc_only && (itf == IF_AS_OUT || itf == IF_AS_IN)) stream_arm(itf, (uint8_t)s_req_value);
                break;
            case USB_CLEAR_FEATURE:
                if ((s_req_type & USB_REQ_RECIP_MASK) == USB_REQ_RECIP_ENDP && (uint8_t)s_req_index == 0x85)
                { USBHSD->UEP5_TX_CTRL = USBHS_UEP_T_RES_NAK; s_cdc_tx_busy = 0; }
                if ((s_req_type & USB_REQ_RECIP_MASK) == USB_REQ_RECIP_ENDP && (uint8_t)s_req_index == 0x05 && !s_cdc_rx_paused)
                    USBHSD->UEP5_RX_CTRL = USBHS_UEP_R_RES_ACK;
                break;
            case USB_SET_FEATURE: break;
            case USB_GET_STATUS: s_ep0[0] = 0; s_ep0[1] = 0; if (s_req_len > 2) s_req_len = 2; break;
            default: err = 1; break;
        }
    }
    else err = 1;

    if (err)
    {
        USBHSD->UEP0_TX_CTRL = USBHS_UEP_T_TOG_DATA1 | USBHS_UEP_T_RES_STALL;
        USBHSD->UEP0_RX_CTRL = USBHS_UEP_R_TOG_DATA1 | USBHS_UEP_R_RES_STALL;
        return;
    }
    if (s_req_type & USB_REQ_TYP_IN)
    {
        len = s_req_len > EP0_SIZE ? EP0_SIZE : s_req_len;
        s_req_len -= len;
        USBHSD->UEP0_TX_LEN = len;
        USBHSD->UEP0_TX_CTRL = USBHS_UEP_T_TOG_DATA1 | USBHS_UEP_T_RES_ACK;
    }
    else if (s_req_len == 0)
    {
        USBHSD->UEP0_TX_LEN = 0;
        USBHSD->UEP0_TX_CTRL = USBHS_UEP_T_TOG_DATA1 | USBHS_UEP_T_RES_ACK;
    }
    else
        USBHSD->UEP0_RX_CTRL = USBHS_UEP_R_TOG_DATA1 | USBHS_UEP_R_RES_ACK;
}

/* ======================= CDC console ======================= */
/* Console OUT with flow control: a packet (up to 512 B) is copied into the 256 B shared ring
 * as far as it fits; the endpoint is re-armed only when the whole packet is in the ring, so
 * the host is NAKed meanwhile instead of bytes being dropped (bootflash.py / rpflash send 4 KB
 * blocks). Called from the USB interrupt (new packet) and from Usb_Poll (rest of a packet);
 * the two never overlap because a new packet can only arrive after the re-arm. */
static void cdc_rx_drain(void)
{
    uint32_t off = s_cdc_rx_off, len = s_cdc_rx_len;
    uint32_t h = SHM.con_rx_head;
    while (off < len)
    {
        uint32_t nh = (h + 1) % SHM_CON_RX_SIZE;
        if (nh == SHM.con_rx_tail) break;                    /* ring full: keep the rest */
        SHM.con_rx[h] = s_ep5rx[off++];
        h = nh;
    }
    SHM.con_rx_head = h;
    s_cdc_rx_off = off;
    if (off < len) { s_cdc_rx_paused = 1; return; }
    s_cdc_rx_paused = 0;
    USBHSD->UEP5_RX_DMA = (uint32_t)s_ep5rx;               /* packet consumed: accept the next */
    USBHSD->UEP5_RX_CTRL = (USBHSD->UEP5_RX_CTRL & ~USBHS_UEP_R_RES_MASK) | USBHS_UEP_R_RES_ACK;
}

/* V5F printf (DEBUG=0: no UART on this core): debug.c _write -> Debug_Mirror -> this ring,
 * merged into the CDC output by cdc_tx_pump at line boundaries. Kept while no terminal is
 * open (new text is dropped when full), so the boot log is still there when one connects. */
#define VLOG_SIZE 4096u
static uint8_t s_vlog[VLOG_SIZE];
static uint32_t s_vlog_h, s_vlog_t;

void Debug_Mirror(const char *buf, int size)
{
    uint32_t h = s_vlog_h;
    for (int i = 0; i < size; i++)
    {
        uint32_t nh = (h + 1u) % VLOG_SIZE;
        if (nh == s_vlog_t) break;
        s_vlog[h] = (uint8_t)buf[i];
        h = nh;
    }
    s_vlog_h = h;
}

static void cdc_tx_pump(void)
{
    static uint8_t src, midline;         /* 0 = V3F (SHM ring), 1 = V5F log; switch only after '\n' */
    if (!s_config || s_cdc_tx_busy) return;
    uint32_t t = SHM.con_tx_tail, h = SHM.con_tx_head;
    if (!s_cdc_open) { SHM.con_tx_tail = h; return; }        /* nobody listening: discard */
    static uint32_t stall;               /* a prompt without '\n' must not block the other source */
    if (midline && (src == 0 ? t == h : s_vlog_t == s_vlog_h)) { if (++stall > 5000u) midline = 0; }
    else stall = 0;
    if (!midline)
    {
        if (src == 0 && t == h && s_vlog_t != s_vlog_h) src = 1;
        else if (src == 1 && s_vlog_t == s_vlog_h && t != h) src = 0;
    }
    uint32_t max = (s_hs ? CDC_PKT_HS : CDC_PKT_FS) - 1;     /* always a short packet: no ZLP */
    uint32_t n = 0;
    if (src == 1)
    {
        uint32_t vt = s_vlog_t, vh = s_vlog_h;
        if (vt == vh) return;
        while (vt != vh && n < max)
        {
            uint8_t c = s_vlog[vt];
            s_ep5tx[n++] = c;
            vt = (vt + 1u) % VLOG_SIZE;
            midline = c != '\n';
            if (!midline && t != h) break;                   /* let the V3F in between lines */
        }
        s_vlog_t = vt;
    }
    else
    {
        if (t == h) return;
        while (t != h && n < max)
        {
            uint8_t c = SHM.con_tx[t];
            s_ep5tx[n++] = c;
            t = (t + 1) % SHM_CON_TX_SIZE;
            midline = c != '\n';
            if (!midline && s_vlog_t != s_vlog_h) break;
        }
        SHM.con_tx_tail = t;
    }
    s_cdc_tx_busy = 1;
    USBHSD->UEP5_TX_DMA = (uint32_t)s_ep5tx;
    USBHSD->UEP5_TX_LEN = (uint16_t)n;
    USBHSD->UEP5_TX_CTRL = (USBHSD->UEP5_TX_CTRL & ~USBHS_UEP_T_RES_MASK) | USBHS_UEP_T_RES_ACK;
}

/* ======================= endpoint completion handlers ======================= */
static void ep0_out(void)
{
    USBHSD->UEP0_RX_CTRL &= ~USBHS_UEP_R_DONE;
    if (USBHSD->UEP0_RX_CTRL & USBHS_UEP_R_SETUP_IS) { handle_setup(); return; }
    /* data stage of SET_CUR (sample rate) / SET_LINE_CODING */
    USBHSD->UEP0_RX_CTRL = USBHS_UEP_R_RES_NAK;
    if (s_clk_set)
    {
        uint32_t r;
        memcpy(&r, s_ep0, 4);
        if (r == 48000u || r == 96000u) s_rate_req = r;               /* main loop switches */
        s_clk_set = 0;
    }
    else if (s_req_code == CDC_SET_LINE_CODING) memcpy(s_line_coding, s_ep0, 7);
    s_req_len = 0;
    USBHSD->UEP0_TX_LEN = 0;
    USBHSD->UEP0_TX_CTRL = USBHS_UEP_T_TOG_DATA1 | USBHS_UEP_T_RES_ACK;
}

static void ep0_in(void)
{
    USBHSD->UEP0_TX_CTRL &= ~USBHS_UEP_T_DONE;
    if (s_req_len == 0) USBHSD->UEP0_RX_CTRL = USBHS_UEP_R_TOG_DATA1 | USBHS_UEP_R_RES_ACK;
    if ((s_req_type & USB_REQ_TYP_MASK) == USB_REQ_TYP_STANDARD && s_req_code == USB_GET_DESCRIPTOR && s_req_len)
    {
        ep0_send_desc();
        USBHSD->UEP0_TX_CTRL ^= USBHS_UEP_T_TOG_DATA1;
        USBHSD->UEP0_TX_CTRL = (USBHSD->UEP0_TX_CTRL & ~USBHS_UEP_T_RES_MASK) | USBHS_UEP_T_RES_ACK;
    }
    else if (s_req_code == USB_SET_ADDRESS && (s_req_type & USB_REQ_TYP_MASK) == USB_REQ_TYP_STANDARD)
        USBHSD->DEV_AD = s_addr;
}

static void ep1_out(void)                      /* playback audio */
{
    USBHSD->UEP1_RX_CTRL &= ~USBHS_UEP_R_DONE;
    if (s_alt_out) play_packet(USBHSD->UEP1_RX_LEN);
    USBHSD->UEP1_RX_DMA = (uint32_t)s_ep1;
    USBHSD->UEP1_RX_CTRL = s_alt_out ? USBHS_UEP_R_RES_ACK : USBHS_UEP_R_RES_NAK;
}

static void ep2_in(void)                       /* capture audio: next packet */
{
    USBHSD->UEP2_TX_CTRL &= ~USBHS_UEP_T_DONE;
    if (s_alt_in)
    {
        USBHSD->UEP2_TX_LEN = (uint16_t)cap_build_packet();
        USBHSD->UEP2_TX_CTRL ^= USBHS_UEP_T_TOG_DATA1;
        USBHSD->UEP2_TX_CTRL = (USBHSD->UEP2_TX_CTRL & ~USBHS_UEP_T_RES_MASK) | USBHS_UEP_T_RES_ACK;
    }
    else
        USBHSD->UEP2_TX_CTRL = (USBHSD->UEP2_TX_CTRL & ~USBHS_UEP_T_RES_MASK) | USBHS_UEP_T_RES_NAK;
}

static void ep3_in(void)                       /* feedback */
{
    USBHSD->UEP3_TX_CTRL &= ~USBHS_UEP_T_DONE;
    if (s_alt_out)
    {
        fb_store();
        USBHSD->UEP3_TX_LEN = 4;
        USBHSD->UEP3_TX_CTRL ^= USBHS_UEP_T_TOG_DATA1;
        USBHSD->UEP3_TX_CTRL = (USBHSD->UEP3_TX_CTRL & ~USBHS_UEP_T_RES_MASK) | USBHS_UEP_T_RES_ACK;
    }
    else
        USBHSD->UEP3_TX_CTRL = (USBHSD->UEP3_TX_CTRL & ~USBHS_UEP_T_RES_MASK) | USBHS_UEP_T_RES_NAK;
}

static void ep5_out(void)                      /* console keys */
{
    USBHSD->UEP5_RX_CTRL &= ~USBHS_UEP_R_DONE;
    USBHSD->UEP5_RX_CTRL ^= USBHS_UEP_R_TOG_DATA1;
    /* hold the endpoint at NAK until the packet is drained; re-arming the buffer for every
     * packet is still needed (without it only the first packet after a reset arrived) */
    USBHSD->UEP5_RX_CTRL = (USBHSD->UEP5_RX_CTRL & ~USBHS_UEP_R_RES_MASK) | USBHS_UEP_R_RES_NAK;
    s_cdc_rx_len = USBHSD->UEP5_RX_LEN;
    s_cdc_rx_off = 0;
    cdc_rx_drain();
}

static void ep5_in(void)                       /* console packet sent */
{
    USBHSD->UEP5_TX_CTRL &= ~USBHS_UEP_T_DONE;
    USBHSD->UEP5_TX_LEN = 0;
    USBHSD->UEP5_TX_CTRL ^= USBHS_UEP_T_TOG_DATA1;
    USBHSD->UEP5_TX_CTRL = (USBHSD->UEP5_TX_CTRL & ~USBHS_UEP_T_RES_MASK) | USBHS_UEP_T_RES_NAK;
    s_cdc_tx_busy = 0;
}

/* Every data endpoint whose DONE bit is set. INT_ST only names ONE endpoint per interrupt;
 * with 8000 audio packets/s two completions regularly coincide, and a DONE left set makes
 * the controller NAK that endpoint for good (seen: console OUT dead, the host's write hung). */
static void service_done(void)
{
    if (USBHSD->UEP1_RX_CTRL & USBHS_UEP_R_DONE) ep1_out();
    if (USBHSD->UEP2_TX_CTRL & USBHS_UEP_T_DONE) ep2_in();
    if (USBHSD->UEP3_TX_CTRL & USBHS_UEP_T_DONE) ep3_in();
    if (USBHSD->UEP5_RX_CTRL & USBHS_UEP_R_DONE) ep5_out();
    if (USBHSD->UEP5_TX_CTRL & USBHS_UEP_T_DONE) ep5_in();
}

uint32_t Usb_RequestedRate(void) { return s_rate_req; }

/* new device rate (called by the main loop around the link restart) */
void Usb_SetRate(uint32_t rate)
{
    s_rate = rate;
    s_fpm = rate / 8000u;
    s_play_target = 4 * (int32_t)s_fpm;          /* 0.5 ms */
    s_play_min = (int32_t)s_fpm + 2;
    s_fb_nom = s_fpm << 16;
    s_fb = s_fb_nom;
    s_play_started = 0;
    fb_store();
}

void Usb_SetNetMode(int on) { s_mode_want = (uint8_t)(on != 0); }
int Usb_NetMode(void) { return s_cdc_only; }

/* change of personality: detach (the host sees an unplug), then attach with the other descriptors */
static void mode_poll(void)
{
    uint32_t now = Sys_Ms();
    if (s_mode_state == 0 && s_mode_want != s_cdc_only)
    {
        NVIC_DisableIRQ(USBHS_IRQn);
        USBHSD->CONTROL = USBHS_UD_RST_SIE | USBHS_UD_RST_LINK;   /* pull-up off */
        s_config = 0;
        s_cdc_open = 0;
        s_alt_out = s_alt_in = 0;
        if (s_play_started) play_silence();
        s_mode_state = 1;
        s_mode_t = now + 400u;
        return;
    }
    if (s_mode_state == 1 && Sys_Due(now, s_mode_t))
    {
        s_cdc_only = s_mode_want;
        USBHSD->CONTROL = USBHS_UD_RST_LINK | USBHS_UD_PHY_SUSPENDM;
        USBHSD->DEV_AD = 0;
        endp_init();
        USBHSD->BASE_MODE = USBHS_UD_SPEED_HIGH;
        USBHSD->CONTROL = USBHS_UD_DEV_EN | USBHS_UD_DMA_EN | USBHS_UD_LPM_EN | USBHS_UD_PHY_SUSPENDM;
        NVIC_EnableIRQ(USBHS_IRQn);
        s_mode_state = 0;
        printf("USB: %s\r\n", s_cdc_only ? "console only (network audio, 1209:A418)" : "audio + console (1209:A417)");
    }
}

void Usb_Poll(void)
{
    mode_poll();
    if (s_mode_state) return;
    static uint32_t n;
    if ((++n & 0xFFu) == 0)                    /* safety net for a missed completion, not every pass */
    {
        NVIC_DisableIRQ(USBHS_IRQn);
        service_done();
        NVIC_EnableIRQ(USBHS_IRQn);
    }
    cdc_tx_pump();
    if (s_cdc_rx_paused)                       /* console packet only partly in the ring */
    {
        NVIC_DisableIRQ(USBHS_IRQn);
        if (s_cdc_rx_paused) cdc_rx_drain();
        NVIC_EnableIRQ(USBHS_IRQn);
    }
    SHM.usb_state = (s_config ? 1u : 0u) | (s_alt_out ? 2u : 0u) | (s_alt_in ? 4u : 0u) | (s_cdc_open ? 8u : 0u);
}

/* ======================= interrupt ======================= */
void USBHS_IRQHandler(void)
{
    uint8_t fg = USBHSD->INT_FG, st = USBHSD->INT_ST;

    if (fg & USBHS_UDIF_TRANSFER)
    {
        if ((st & USBHS_UDIS_EP_ID_MASK) == 0)
        {
            if (!(st & USBHS_UDIS_EP_DIR)) ep0_out(); else ep0_in();
        }
        service_done();
        USBHSD->INT_FG = USBHS_UDIF_TRANSFER;
    }
    else if (fg & USBHS_UDIF_BUS_RST)
    {
        s_config = 0;
        s_addr = 0;
        s_cdc_open = 0;
        USBHSD->DEV_AD = 0;
        endp_init();
        if (s_play_started) play_silence();
        USBHSD->INT_FG = USBHS_UDIF_BUS_RST;
    }
    else
        USBHSD->INT_FG = fg;
}
