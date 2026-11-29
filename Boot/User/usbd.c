/*
 * usbd.c - minimal USB-HS CDC-ACM device for the bootloader (see usbd.h).
 * Register handling follows WCH's EVT example EXAM/USBHS/DEVICE/SimulateCDC
 * (ch32h417_usbhs_device.c), reduced to what a request/response protocol needs.
 */
#include <string.h>
#include "debug.h"
#include "ch32h417_usb.h"
#include "usbd.h"

#define EP0_SIZE      64
#define HS_PACK       512
#define FS_PACK       64

#define CDC_SET_LINE_CODING   0x20
#define CDC_GET_LINE_CODING   0x21
#define CDC_SET_LINE_CTLSTE   0x22
#define CDC_SEND_BREAK        0x23

/* ---------------- descriptors ---------------- */
static const uint8_t DevDescr[] = {
    0x12, 0x01, 0x00, 0x02, 0x02, 0x00, 0x00, EP0_SIZE,
    (uint8_t)USBD_VID, (uint8_t)(USBD_VID >> 8), (uint8_t)USBD_PID, (uint8_t)(USBD_PID >> 8),
    0x01, 0x00, 0x01, 0x02, 0x03, 0x01
};

#define CFG_DESCR(PK) {                                                         \
    0x09, 0x02, 0x43, 0x00, 0x02, 0x01, 0x00, 0x80, 0x32,                      \
    0x09, 0x04, 0x00, 0x00, 0x01, 0x02, 0x02, 0x01, 0x00,                      \
    0x05, 0x24, 0x00, 0x10, 0x01,                                              \
    0x05, 0x24, 0x01, 0x00, 0x01,                                              \
    0x04, 0x24, 0x02, 0x02,                                                    \
    0x05, 0x24, 0x06, 0x00, 0x01,                                              \
    0x07, 0x05, 0x83, 0x03, FS_PACK, 0x00, 0x01,                               \
    0x09, 0x04, 0x01, 0x00, 0x02, 0x0A, 0x00, 0x00, 0x00,                      \
    0x07, 0x05, 0x02, 0x02, (uint8_t)(PK), (uint8_t)((PK) >> 8), 0x00,         \
    0x07, 0x05, 0x82, 0x02, (uint8_t)(PK), (uint8_t)((PK) >> 8), 0x00 }
static const uint8_t CfgDescrHS[] = CFG_DESCR(HS_PACK);
static const uint8_t CfgDescrFS[] = CFG_DESCR(FS_PACK);

static const uint8_t LangDescr[] = { 0x04, 0x03, 0x09, 0x04 };
static const uint8_t ManuDescr[] = { 16, 0x03, 'A',0,'u',0,'d',0,'i',0,'o',0,'I',0,'F',0 };
static const uint8_t ProdDescr[] = { 38, 0x03, 'A',0,'u',0,'d',0,'i',0,'o',0,'I',0,'F',0,' ',0,
                                     'B',0,'o',0,'o',0,'t',0,'l',0,'o',0,'a',0,'d',0,'e',0,'r',0 };
static const uint8_t SerDescr[]  = { 10, 0x03, '0',0,'0',0,'0',0,'1',0 };
static const uint8_t QualDescr[] = { 0x0A, 0x06, 0x00, 0x02, 0x02, 0x00, 0x00, 0x40, 0x01, 0x00 };
static uint8_t OtherSpeed[sizeof(CfgDescrHS)];

/* ---------------- state ---------------- */
static __attribute__((aligned(4))) uint8_t s_ep0[EP0_SIZE];
static __attribute__((aligned(4))) uint8_t s_tx[HS_PACK];
static __attribute__((aligned(4))) uint8_t s_ep3[FS_PACK];
static __attribute__((aligned(4))) uint8_t s_rx[USBD_RX_SIZE];
static volatile uint32_t s_rx_len;
static volatile uint8_t  s_rx_paused, s_tx_busy, s_config, s_addr, s_hs;
static uint8_t s_line_coding[7] = { 0x00, 0xC2, 0x01, 0x00, 0x00, 0x00, 0x08 };   /* 115200 8N1 */

volatile uint32_t g_usb_irq, g_usb_rst, g_usb_setup, g_usb_last_setup[2], g_usb_rx_pkts, g_usb_rx_dup;
static const uint8_t *s_desc;
static uint8_t  s_req_type, s_req_code;
static uint16_t s_req_value, s_req_len;

static void usb_service(void);

static void rx_arm(void)
{
    if (USBD_RX_SIZE - s_rx_len >= HS_PACK)
    {
        USBHSD->UEP2_RX_DMA = (uint32_t)&s_rx[s_rx_len];
        USBHSD->UEP2_RX_CTRL = (USBHSD->UEP2_RX_CTRL & ~USBHS_UEP_R_RES_MASK) | USBHS_UEP_R_RES_ACK;
        s_rx_paused = 0;
    }
    else
    {
        USBHSD->UEP2_RX_CTRL = (USBHSD->UEP2_RX_CTRL & ~USBHS_UEP_R_RES_MASK) | USBHS_UEP_R_RES_NAK;
        s_rx_paused = 1;
    }
}

static void endp_init(void)
{
    USBHSD->UEP_TX_EN = USBHS_UEP0_T_EN | USBHS_UEP2_T_EN | USBHS_UEP3_T_EN;
    USBHSD->UEP_RX_EN = USBHS_UEP0_R_EN | USBHS_UEP2_R_EN;
    USBHSD->UEP0_MAX_LEN = EP0_SIZE;
    USBHSD->UEP2_MAX_LEN = HS_PACK;
    USBHSD->UEP3_MAX_LEN = FS_PACK;
    USBHSD->UEP0_DMA = (uint32_t)s_ep0;
    USBHSD->UEP2_TX_DMA = (uint32_t)s_tx;
    USBHSD->UEP3_TX_DMA = (uint32_t)s_ep3;
    USBHSD->UEP0_TX_LEN = 0;
    USBHSD->UEP0_TX_CTRL = USBHS_UEP_T_RES_NAK;
    USBHSD->UEP0_RX_CTRL = USBHS_UEP_R_RES_ACK;
    USBHSD->UEP2_TX_LEN = 0;
    USBHSD->UEP2_TX_CTRL = USBHS_UEP_T_RES_NAK;
    USBHSD->UEP2_RX_CTRL = USBHS_UEP_R_RES_ACK;
    USBHSD->UEP3_TX_LEN = 0;
    USBHSD->UEP3_TX_CTRL = USBHS_UEP_T_RES_NAK;
    s_tx_busy = 0;
    rx_arm();
}

static void rcc_init(FunctionalState on)
{
    if (on)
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
    else
    {
        RCC_HBPeriphClockCmd(RCC_HBPeriph_USBHS, DISABLE);
        RCC_UTMIcmd(DISABLE);
        if ((RCC->PLLCFGR & RCC_SYSPLL_SEL) != RCC_SYSPLL_USBHS) RCC_USBHS_PLLCmd(DISABLE);
    }
}

void Usbd_Init(void)
{
    RCC_HB2PeriphClockCmd(RCC_HB2Periph_AFIO | RCC_HB2Periph_GPIOB, ENABLE);
    GPIO_PinRemapConfig(GPIO_Remap_SWJ_Disable, ENABLE);       /* PB8/PB9: SDI debug -> USB */
    s_rx_len = 0;
    rcc_init(ENABLE);
    USBHSD->CONTROL = USBHS_UD_RST_LINK | USBHS_UD_PHY_SUSPENDM;
    USBHSD->INT_EN = USBHS_UDIE_BUS_RST | USBHS_UDIE_SUSPEND | USBHS_UDIE_BUS_SLEEP |
                     USBHS_UDIE_LPM_ACT | USBHS_UDIE_TRANSFER | USBHS_UDIE_LINK_RDY;
    endp_init();
    USBHSD->BASE_MODE = USBHS_UD_SPEED_HIGH;
    USBHSD->CONTROL = USBHS_UD_DEV_EN | USBHS_UD_DMA_EN | USBHS_UD_LPM_EN | USBHS_UD_PHY_SUSPENDM;
    /* polled, no interrupt: the USBHS interrupt never reached the V3F core here (0 events) */
    NVIC_DisableIRQ(USBHS_IRQn);
}

void Usbd_Poll(void)
{
    for (int i = 0; i < 8 && USBHSD->INT_FG; i++) usb_service();
}

void Usbd_Debug(void)
{
    printf("USB: rx %lu dup %lu int_fg 0x%02X int_en 0x%02X alloc %lu own %lu | ",
           (unsigned long)g_usb_rx_pkts, (unsigned long)g_usb_rx_dup, USBHSD->INT_FG, USBHSD->INT_EN,
           (unsigned long)NVIC->IALLOCR[USBHS_IRQn], (unsigned long)NVIC_OwnCoreGetAllocateIRQ(USBHS_IRQn));
    printf("USB: irq %lu rst %lu setup %lu last %08lX %08lX cfg %u hs %u mis 0x%02X ctrl 0x%02X\r\n",
           (unsigned long)g_usb_irq, (unsigned long)g_usb_rst, (unsigned long)g_usb_setup,
           (unsigned long)g_usb_last_setup[0], (unsigned long)g_usb_last_setup[1], s_config,
           (USBHSD->MIS_ST & USBHS_UDMS_HS_MOD) ? 1 : 0, USBHSD->MIS_ST, USBHSD->CONTROL);
}

void Usbd_Deinit(void)
{
    NVIC_DisableIRQ(USBHS_IRQn);
    USBHSD->CONTROL = USBHS_UD_RST_SIE | USBHS_UD_RST_LINK;
    rcc_init(DISABLE);
}

int Usbd_Configured(void) { return s_config != 0; }
uint32_t Usbd_RxLen(void) { return s_rx_len; }
uint8_t *Usbd_RxBuf(void) { return s_rx; }

void Usbd_RxDone(uint32_t used)
{
    if (used >= s_rx_len) s_rx_len = 0;
    else { memmove(s_rx, s_rx + used, s_rx_len - used); s_rx_len -= used; }
    /* Always re-point the OUT DMA: the buffer was compacted, the next packet must land right
     * after the remaining bytes (before: DMA kept the old offset -> stale frames re-parsed). */
    rx_arm();
}

int Usbd_Tx(const uint8_t *p, uint32_t n, uint32_t timeout_ms)
{
    uint32_t max = s_hs ? HS_PACK : FS_PACK;
    uint32_t k;
    do                                      /* a final full packet is followed by a ZLP */
    {
        k = n > max ? max : n;
        uint32_t t = 0;
        while (s_tx_busy) { Usbd_Poll(); Delay_Us(10); if (++t > timeout_ms * 100u) return -1; }
        memcpy(s_tx, p, k);
        s_tx_busy = 1;
        USBHSD->UEP2_TX_LEN = (uint16_t)k;
        USBHSD->UEP2_TX_CTRL = (USBHSD->UEP2_TX_CTRL & ~USBHS_UEP_T_RES_MASK) | USBHS_UEP_T_RES_ACK;
        p += k;
        n -= k;
    } while (n > 0 || k == max);
    uint32_t t = 0;
    while (s_tx_busy) { Usbd_Poll(); Delay_Us(10); if (++t > timeout_ms * 100u) return -1; }
    return 0;
}

/* ---------------- control requests ---------------- */
static void ep0_stall(void)
{
    USBHSD->UEP0_TX_CTRL = USBHS_UEP_T_TOG_DATA1 | USBHS_UEP_T_RES_STALL;
    USBHSD->UEP0_RX_CTRL = USBHS_UEP_R_TOG_DATA1 | USBHS_UEP_R_RES_STALL;
}

static void ep0_send_desc(void)
{
    uint16_t len = s_req_len >= EP0_SIZE ? EP0_SIZE : s_req_len;
    memcpy(s_ep0, s_desc, len);
    s_desc += len;
    s_req_len -= len;
    USBHSD->UEP0_TX_LEN = len;
}

static void handle_setup(void)
{
    PUSB_SETUP_REQ r = (PUSB_SETUP_REQ)s_ep0;
    g_usb_setup++;
    g_usb_last_setup[0] = ((uint32_t *)s_ep0)[0];
    g_usb_last_setup[1] = ((uint32_t *)s_ep0)[1];
    s_req_type = r->bRequestType;
    s_req_code = r->bRequest;
    s_req_value = r->wValue;
    s_req_len = r->wLength;
    uint16_t len = 0;
    int err = 0;

    if ((s_req_type & USB_REQ_TYP_MASK) == USB_REQ_TYP_CLASS)
    {
        switch (s_req_code)
        {
            case CDC_GET_LINE_CODING: memcpy(s_ep0, s_line_coding, 7); len = 7; break;
            case CDC_SET_LINE_CODING: case CDC_SET_LINE_CTLSTE: case CDC_SEND_BREAK: break;
            default: err = 1; break;
        }
        if (!err && (s_req_type & USB_REQ_TYP_IN) && s_req_len > len) s_req_len = len;
    }
    else if ((s_req_type & USB_REQ_TYP_MASK) == USB_REQ_TYP_STANDARD)
    {
        switch (s_req_code)
        {
            case USB_GET_DESCRIPTOR:
                switch ((uint8_t)(s_req_value >> 8))
                {
                    case USB_DESCR_TYP_DEVICE: s_desc = DevDescr; len = sizeof(DevDescr); break;
                    case USB_DESCR_TYP_CONFIG:
                        s_hs = (USBHSD->MIS_ST & USBHS_UDMS_HS_MOD) ? 1 : 0;
                        s_desc = s_hs ? CfgDescrHS : CfgDescrFS;
                        len = sizeof(CfgDescrHS);
                        break;
                    case USB_DESCR_TYP_STRING:
                        switch ((uint8_t)s_req_value)
                        {
                            case 0: s_desc = LangDescr; len = sizeof(LangDescr); break;
                            case 1: s_desc = ManuDescr; len = sizeof(ManuDescr); break;
                            case 2: s_desc = ProdDescr; len = sizeof(ProdDescr); break;
                            case 3: s_desc = SerDescr;  len = sizeof(SerDescr);  break;
                            default: err = 1; break;
                        }
                        break;
                    case USB_DESCR_TYP_QUALIF: s_desc = QualDescr; len = sizeof(QualDescr); break;
                    case USB_DESCR_TYP_SPEED:
                        memcpy(OtherSpeed, s_hs ? CfgDescrFS : CfgDescrHS, sizeof(OtherSpeed));
                        OtherSpeed[1] = 0x07;
                        s_desc = OtherSpeed;
                        len = sizeof(OtherSpeed);
                        break;
                    default: err = 1; break;
                }
                if (!err)
                {
                    if (s_req_len > len) s_req_len = len;
                    ep0_send_desc();
                    USBHSD->UEP0_TX_CTRL = USBHS_UEP_T_TOG_DATA1 | USBHS_UEP_T_RES_ACK;
                    return;
                }
                break;
            case USB_SET_ADDRESS: s_addr = (uint8_t)s_req_value; break;
            case USB_GET_CONFIGURATION: s_ep0[0] = s_config; if (s_req_len > 1) s_req_len = 1; break;
            case USB_SET_CONFIGURATION: s_config = (uint8_t)s_req_value; break;
            case USB_GET_INTERFACE: s_ep0[0] = 0; if (s_req_len > 1) s_req_len = 1; break;
            case USB_SET_INTERFACE: break;
            case USB_CLEAR_FEATURE:
                if ((s_req_type & USB_REQ_RECIP_MASK) == USB_REQ_RECIP_ENDP)
                {
                    switch ((uint8_t)r->wIndex)
                    {
                        case 0x82: USBHSD->UEP2_TX_CTRL = USBHS_UEP_T_RES_NAK; s_tx_busy = 0; break;
                        case 0x02: USBHSD->UEP2_RX_CTRL = USBHS_UEP_R_RES_ACK; break;
                        case 0x83: USBHSD->UEP3_TX_CTRL = USBHS_UEP_T_RES_NAK; break;
                        default: break;
                    }
                }
                break;
            case USB_SET_FEATURE: break;
            case USB_GET_STATUS: s_ep0[0] = 0; s_ep0[1] = 0; if (s_req_len > 2) s_req_len = 2; break;
            default: err = 1; break;
        }
    }
    else err = 1;

    if (err) { ep0_stall(); return; }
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

/* Polled from the main loop (Usbd_Poll): no interrupt needed. */
static void usb_service(void)
{
    uint8_t fg = USBHSD->INT_FG, st = USBHSD->INT_ST;
    if (!fg) return;
    g_usb_irq++;

    if (fg & USBHS_UDIF_TRANSFER)
    {
        uint8_t ep = st & USBHS_UDIS_EP_ID_MASK;
        if (!(st & USBHS_UDIS_EP_DIR))               /* SETUP / OUT */
        {
            if (ep == 0 && (USBHSD->UEP0_RX_CTRL & USBHS_UEP_R_DONE))
            {
                USBHSD->UEP0_RX_CTRL &= ~USBHS_UEP_R_DONE;
                if (USBHSD->UEP0_RX_CTRL & USBHS_UEP_R_SETUP_IS) handle_setup();
                else
                {
                    USBHSD->UEP0_RX_CTRL = USBHS_UEP_R_RES_NAK;
                    if (s_req_code == CDC_SET_LINE_CODING) memcpy(s_line_coding, s_ep0, 7);
                    s_req_len = 0;
                    USBHSD->UEP0_TX_LEN = 0;
                    USBHSD->UEP0_TX_CTRL = USBHS_UEP_T_TOG_DATA1 | USBHS_UEP_T_RES_ACK;
                }
            }
            else if (ep == 2 && (USBHSD->UEP2_RX_CTRL & USBHS_UEP_R_DONE))
            {
                /* polled: act on each packet once (DONE bit), and drop a retransmitted
                 * packet whose data toggle does not match (it was already accepted) */
                uint8_t ctrl = USBHSD->UEP2_RX_CTRL;
                USBHSD->UEP2_RX_CTRL = ctrl & ~USBHS_UEP_R_DONE;
                if (ctrl & USBHS_UEP_R_TOG_MATCH)
                {
                    USBHSD->UEP2_RX_CTRL ^= USBHS_UEP_R_TOG_DATA1;
                    s_rx_len += USBHSD->UEP2_RX_LEN;
                    g_usb_rx_pkts++;
                }
                else
                    g_usb_rx_dup++;
                rx_arm();
            }
        }
        else                                          /* IN */
        {
            if (ep == 0 && (USBHSD->UEP0_TX_CTRL & USBHS_UEP_T_DONE))
            {
                USBHSD->UEP0_TX_CTRL &= ~USBHS_UEP_T_DONE;
                if (s_req_len == 0) USBHSD->UEP0_RX_CTRL = USBHS_UEP_R_TOG_DATA1 | USBHS_UEP_R_RES_ACK;
                if ((s_req_type & USB_REQ_TYP_MASK) == USB_REQ_TYP_STANDARD)
                {
                    if (s_req_code == USB_GET_DESCRIPTOR)
                    {
                        ep0_send_desc();
                        USBHSD->UEP0_TX_CTRL ^= USBHS_UEP_T_TOG_DATA1;
                        USBHSD->UEP0_TX_CTRL = (USBHSD->UEP0_TX_CTRL & ~USBHS_UEP_T_RES_MASK) | USBHS_UEP_T_RES_ACK;
                    }
                    else if (s_req_code == USB_SET_ADDRESS)
                        USBHSD->DEV_AD = s_addr;
                    else
                        USBHSD->UEP0_TX_LEN = 0;
                }
            }
            else if (ep == 2 && (USBHSD->UEP2_TX_CTRL & USBHS_UEP_T_DONE))
            {
                USBHSD->UEP2_TX_CTRL &= ~USBHS_UEP_T_DONE;
                USBHSD->UEP2_TX_LEN = 0;
                USBHSD->UEP2_TX_CTRL ^= USBHS_UEP_T_TOG_DATA1;
                USBHSD->UEP2_TX_CTRL = (USBHSD->UEP2_TX_CTRL & ~USBHS_UEP_T_RES_MASK) | USBHS_UEP_T_RES_NAK;
                s_tx_busy = 0;
            }
            else if (ep == 3 && (USBHSD->UEP3_TX_CTRL & USBHS_UEP_T_DONE))
            {
                USBHSD->UEP3_TX_CTRL &= ~USBHS_UEP_T_DONE;
                USBHSD->UEP3_TX_CTRL ^= USBHS_UEP_T_TOG_DATA1;
                USBHSD->UEP3_TX_CTRL = (USBHSD->UEP3_TX_CTRL & ~USBHS_UEP_T_RES_MASK) | USBHS_UEP_T_RES_NAK;
            }
        }
        USBHSD->INT_FG = USBHS_UDIF_TRANSFER;          /* write-1-to-clear (harmless if it auto-clears) */
    }
    else if (fg & USBHS_UDIF_BUS_RST)
    {
        g_usb_rst++;
        s_config = 0;
        s_addr = 0;
        USBHSD->DEV_AD = 0;
        endp_init();
        USBHSD->INT_FG = USBHS_UDIF_BUS_RST;
    }
    else
        USBHSD->INT_FG = fg;
}
