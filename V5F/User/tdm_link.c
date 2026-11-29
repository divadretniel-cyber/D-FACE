/*
 * tdm_link.c - DMA-driven TDM8 link V5F <-> RP2354 (see tdm_link.h).
 * Port of the polled V3F test (V3F/User/tdm_test.c, console 'P', 0 errors) to DMA:
 * same SAI B / SPI4 settings and RP handshake, but no CPU in the sample path.
 * Audio: TX slots = USB playback (-> RP -> DAC), RX slots 0/1 = analog inputs, 2..7 = loopback.
 * TdmLink_Poll() computes the input level meters for the V3F UI (SHM.meter_peak).
 */
#include "debug.h"
#include "tdm_link.h"
#include "rta.h"
#include "loud.h"
#include "../../V3F/User/ipc_shared.h"

#define DMA_TX        DMA1_Channel1
#define DMA_TX_MUX    DMA_MuxChannel1
#define DMA_RX        DMA1_Channel2
#define DMA_RX_MUX    DMA_MuxChannel2
#define REQ_SAI_B_TX  114                    /* RM table 10-2 */
#define REQ_SPI4_RX   70

static uint32_t s_tx[TDM_FRAMES * TDM_SLOTS] __attribute__((aligned(32)));
static uint16_t s_rx[TDM_FRAMES * TDM_SLOTS * 2] __attribute__((aligned(32)));
static uint32_t s_rd;                        /* next RX half-word to process */
static uint32_t s_meter_frames = 960u;       /* 20 ms at the current rate */
static volatile uint32_t s_epoch;            /* +1 per link start (mclk.c) */


/* ---------- RP control UART: transmit only (V3F owns the receive side) ---------- */
/* Command to the RP via the V3F (the only USART5 sender, see ipc_shared.h rp_req). Waits until
 * the V3F has sent it (normally < 2 ms, max 500 ms if the V3F main loop is busy). */
static void rp_send(const char *s)
{
    uint32_t seq = SHM.rp_req_seq + 1u;
    int i = 0;
    for (; s[i] && i < 7; i++) SHM.rp_req[i] = s[i];
    SHM.rp_req[i] = 0;
    __asm volatile("fence" ::: "memory");
    SHM.rp_req_seq = seq;
    for (int t = 0; t < 500 && SHM.rp_req_ack != seq; t++) Delay_Ms(1);
}

/* ---------- SAI Block B: async slave TX ---------- */
static void sai_b_init(void)
{
    GPIO_InitTypeDef g = {0};
    SAI_InitTypeDef si = {0};
    SAI_FrameInitTypeDef fi = {0};
    SAI_SlotInitTypeDef sl = {0};

    RCC_HB2PeriphClockCmd(RCC_HB2Periph_AFIO | RCC_HB2Periph_GPIOA | RCC_HB2Periph_SAI, ENABLE);
    GPIO_PinAFConfig(GPIOA, GPIO_PinSource13, GPIO_AF13);    /* SD_B  out */
    GPIO_PinAFConfig(GPIOA, GPIO_PinSource14, GPIO_AF13);    /* SCK_B in  */
    GPIO_PinAFConfig(GPIOA, GPIO_PinSource15, GPIO_AF13);    /* FS_B  in  */
    g.GPIO_Speed = GPIO_Speed_Very_High;
    g.GPIO_Pin = GPIO_Pin_14 | GPIO_Pin_15;
    g.GPIO_Mode = GPIO_Mode_IN_FLOATING;
    GPIO_Init(GPIOA, &g);
    g.GPIO_Pin = GPIO_Pin_13;
    g.GPIO_Mode = GPIO_Mode_AF_PP;
    GPIO_Init(GPIOA, &g);

    SAI_Cmd(SAI_Block_B, DISABLE);
    for (uint32_t t = 0; (SAI_Block_B->CFGR1 & SAI_CFGR1_EN) && t < 1000000u; t++) { }
    si.SAI_NoDivider = SAI_MasterDivider_Disabled;
    si.SAI_AudioMode = SAI_Mode_SlaveTx;
    si.SAI_Protocol = SAI_Free_Protocol;
    si.SAI_DataSize = SAI_DataSize_32b;
    si.SAI_FirstBit = SAI_FirstBit_MSB;
    si.SAI_ClockStrobing = SAI_ClockStrobing_FallingEdge;
    si.SAI_Synchro = SAI_Asynchronous;
    si.SAI_FIFOThreshold = SAI_Threshold_FIFOEmpty;
    SAI_Init(SAI_Block_B, &si);
    fi.SAI_FrameLength = 256;
    fi.SAI_ActiveFrameLength = 1;
    fi.SAI_FSDefinition = SAI_FS_StartFrame;
    fi.SAI_FSPolarity = SAI_FS_ActiveHigh;
    fi.SAI_FSOffset = SAI_FS_BeforeFirstBit;
    SAI_FrameInit(SAI_Block_B, &fi);
    sl.SAI_FirstBitOffset = 0;
    sl.SAI_SlotSize = SAI_SlotSize_32b;
    sl.SAI_SlotNumber = TDM_SLOTS;
    sl.SAI_SlotActive = SAI_SlotActive_ALL;
    SAI_SlotInit(SAI_Block_B, &sl);
    SAI_FlushFIFO(SAI_Block_B);
    SAI_ClearFlag(SAI_Block_B, SAI_FLAG_OVRUDR | SAI_FLAG_AFSDET | SAI_FLAG_LFSDET | SAI_FLAG_WCKCFG);
}

/* ---------- SPI4: slave, 1-line RX, 16 bit, mode 0 ---------- */
static void spi4_init(void)
{
    GPIO_InitTypeDef g = {0};
    SPI_InitTypeDef s = {0};

    RCC_HB1PeriphClockCmd(RCC_HB1Periph_SPI4, ENABLE);
    /* full reset: a stop in mid-word (rate switch) leaves a partly shifted half-word in the
     * SPI, which would offset every following word by 16 bits */
    RCC_HB1PeriphResetCmd(RCC_HB1Periph_SPI4, ENABLE);
    RCC_HB1PeriphResetCmd(RCC_HB1Periph_SPI4, DISABLE);
    RCC_HB2PeriphClockCmd(RCC_HB2Periph_AFIO | RCC_HB2Periph_GPIOE, ENABLE);
    GPIO_PinAFConfig(GPIOE, GPIO_PinSource2, GPIO_AF5);      /* SPI4_SCK  (was USART5 RX) */
    GPIO_PinAFConfig(GPIOE, GPIO_PinSource5, GPIO_AF5);      /* SPI4_MISO (was the IRQ line) */
    g.GPIO_Pin = GPIO_Pin_2 | GPIO_Pin_5;
    g.GPIO_Mode = GPIO_Mode_IN_FLOATING;
    g.GPIO_Speed = GPIO_Speed_Very_High;
    GPIO_Init(GPIOE, &g);

    SPI_Cmd(SPI4, DISABLE);
    s.SPI_Direction = SPI_Direction_1Line_Rx;
    s.SPI_Mode = SPI_Mode_Slave;
    s.SPI_DataSize = SPI_DataSize_16b;
    s.SPI_CPOL = SPI_CPOL_Low;
    s.SPI_CPHA = SPI_CPHA_1Edge;
    s.SPI_NSS = SPI_NSS_Soft;
    s.SPI_BaudRatePrescaler = SPI_BaudRatePrescaler_Mode0;
    s.SPI_FirstBit = SPI_FirstBit_MSB;
    s.SPI_CRCPolynomial = 7;
    SPI_Init(SPI4, &s);
    SPI_NSSInternalSoftwareConfig(SPI4, SPI_NSSInternalSoft_Reset);
}

static void dma_circular(DMA_Channel_TypeDef *ch, uint8_t mux, uint32_t req, uint32_t periph,
                         void *mem, uint32_t count, int to_periph, int halfword)
{
    DMA_InitTypeDef d = {0};
    DMA_DeInit(ch);
    d.DMA_PeripheralBaseAddr = periph;
    d.DMA_Memory0BaseAddr = (uint32_t)mem;
    d.DMA_DIR = to_periph ? DMA_DIR_PeripheralDST : DMA_DIR_PeripheralSRC;
    d.DMA_BufferSize = count;
    d.DMA_PeripheralInc = DMA_PeripheralInc_Disable;
    d.DMA_MemoryInc = DMA_MemoryInc_Enable;
    d.DMA_PeripheralDataSize = halfword ? DMA_PeripheralDataSize_HalfWord : DMA_PeripheralDataSize_Word;
    d.DMA_MemoryDataSize = halfword ? DMA_MemoryDataSize_HalfWord : DMA_MemoryDataSize_Word;
    d.DMA_Mode = DMA_Mode_Circular;
    d.DMA_Priority = DMA_Priority_VeryHigh;
    d.DMA_M2M = DMA_M2M_Disable;
    DMA_Init(ch, &d);
    DMA_MuxChannelConfig(mux, req);
}

int TdmLink_Start(void)
{
    SHM.tdm_state = TDM_STARTING;
    RCC_HBPeriphClockCmd(RCC_HBPeriph_DMA1, ENABLE);

    /* TX starts silent: the RP now routes these slots to the DAC (USB playback writes here) */
    for (uint32_t i = 0; i < TDM_FRAMES * TDM_SLOTS; i++) s_tx[i] = 0;

    /* MCU -> RP: SAI B fed by circular DMA. The DMA fills the FIFO before the block is enabled,
     * so it never starts with an underrun (which would shift every word by a slot). */
    sai_b_init();
    dma_circular(DMA_TX, DMA_TX_MUX, REQ_SAI_B_TX, (uint32_t)&SAI_Block_B->DATAR, s_tx,
                 TDM_FRAMES * TDM_SLOTS, 1, 0);
    SAI_DMACmd(SAI_Block_B, ENABLE);
    DMA_Cmd(DMA_TX, ENABLE);
    Delay_Us(50);
    SAI_Cmd(SAI_Block_B, ENABLE);

    /* RP -> MCU: handshake, SPI4 + circular DMA, start at a frame boundary */
    rp_send("S");                             /* RP: GPIO27/28 -> PIO, clock held low */
    Delay_Ms(50);
    spi4_init();
    dma_circular(DMA_RX, DMA_RX_MUX, REQ_SPI4_RX, (uint32_t)&SPI4->DATAR, s_rx,
                 TDM_FRAMES * TDM_SLOTS * 2, 0, 1);
    SPI_I2S_DMACmd(SPI4, SPI_I2S_DMAReq_Rx, ENABLE);
    DMA_Cmd(DMA_RX, ENABLE);
    SPI_Cmd(SPI4, ENABLE);
    s_rd = 0;
    rp_send("G");                             /* RP: SPI clock starts at the next frame start */

    s_epoch++;
    SHM.tdm_state = TDM_RUNNING;
    return 0;
}

/* Process the RX half-words the DMA has written since the last call. */
void TdmLink_Poll(void)
{
    const uint32_t ring = TDM_FRAMES * TDM_SLOTS * 2;
    uint32_t wr = ring - DMA_GetCurrDataCounter(DMA_RX);     /* next half-word the DMA writes */
    if (wr >= ring) wr = 0;
    uint32_t avail = (wr + ring - s_rd) % ring;
    avail -= avail % (TDM_SLOTS * 2);                        /* whole frames only */
    if (avail > ring - TDM_SLOTS * 2 * 4) SHM.tdm_rx_overrun++;   /* reader is (almost) lapped */

    static uint32_t peak[TDM_SLOTS], nframes;
    static uint64_t sq[2], sq_lo[2];                         /* Line 1/2 loopback: sum of squares */
    static uint64_t sq_in[2];                                /* inputs 1/2: sum of squares, 24 bit */
    static int32_t lp1[2], lp2[2];                           /* bass lowpass states, Q8 of 16 bit */
    const int lpk = s_meter_frames > 960u ? 6 : 5;           /* one-pole ~240 Hz at 48 / 96 kHz */
    while (avail)
    {
        uint32_t f[TDM_SLOTS];
        for (uint32_t s = 0; s < TDM_SLOTS; s++)
        {
            uint32_t i = s_rd + 2u * s;
            f[s] = ((uint32_t)s_rx[i] << 16) | s_rx[i + 1];
            int32_t v = (int32_t)f[s] >> 8;                 /* 24-bit sample */
            uint32_t a = (uint32_t)(v < 0 ? -v : v);
            if (a > peak[s]) peak[s] = a;
            if (s < 2) sq_in[s] += (uint64_t)((int64_t)v * v);
        }
        {
            int32_t l = (int32_t)f[2] >> 16, r = (int32_t)f[3] >> 16;   /* 16-bit resolution */
            sq[0] += (uint32_t)(l * l);
            sq[1] += (uint32_t)(r * r);
            int32_t x[2] = { l, r };
            for (int k = 0; k < 2; k++)
            {
                lp1[k] += ((x[k] << 8) - lp1[k]) >> lpk;
                lp2[k] += (lp1[k] - lp2[k]) >> lpk;
                int32_t b = lp2[k] >> 8;
                sq_lo[k] += (uint32_t)(b * b);
            }
        }
        if (++nframes >= s_meter_frames)                    /* 20 ms: publish meters + debug */
        {
            for (uint32_t s = 0; s < TDM_SLOTS; s++) { SHM.meter_peak[s] = peak[s]; peak[s] = 0; }
            for (int k = 0; k < 2; k++)
            {
                SHM.meter_ms[k] = (uint32_t)(sq[k] / nframes); sq[k] = 0;
                SHM.meter_ms_lo[k] = (uint32_t)(sq_lo[k] / nframes); sq_lo[k] = 0;
                SHM.meter_in_ms[k] = (float)(sq_in[k] / nframes) * (1.0f / 70368744177664.0f);   /* / 2^46 */
                sq_in[k] = 0;
            }
            for (uint32_t s = 0; s < TDM_SLOTS; s++) SHM.tdm_last_rx[s] = f[s];
            SHM.tdm_rx_frames += nframes;
            SHM.meter_seq++;
            nframes = 0;
        }
        if (SHM.link_test)
        {
            int ok = 1;
            for (uint32_t s = 0; s < TDM_SLOTS; s++)
                if (f[s] != 0x10000000u * (s + 1u) + 0x00ABCDE0u + s) ok = 0;
            if (ok) SHM.tdm_rx_good++;
            else { if (!SHM.tdm_rx_bad) for (uint32_t s = 0; s < TDM_SLOTS; s++) SHM.tdm_first_bad[s] = f[s];
                   SHM.tdm_rx_bad++; }
        }
        if (SHM.rta_src == 1)                                   /* inputs 1+2 */
        {
            Rta_Push(((int32_t)f[0] >> 9) + ((int32_t)f[1] >> 9));
            Loud_Push((int32_t)f[0] >> 8, (int32_t)f[1] >> 8);
        }
        s_rd = (s_rd + TDM_SLOTS * 2u) % ring;
        avail -= TDM_SLOTS * 2u;
    }
    /* RTA source USB 1/2: the frames the SAI DMA has already sent (zeros when nothing plays;
     * the USB writer is 48 frames ahead, so these stay valid for ~80 frames) */
    static uint32_t tx_rd;
    uint32_t tr = TdmLink_TxReadFrame();
    if (SHM.rta_src == 0)
        while (tx_rd != tr)
        {
            const uint32_t *fr = &s_tx[tx_rd * TDM_SLOTS];
            Rta_Push(((int32_t)fr[0] >> 9) + ((int32_t)fr[1] >> 9));
            Loud_Push((int32_t)fr[0] >> 8, (int32_t)fr[1] >> 8);
            tx_rd = (tx_rd + 1u) % TDM_FRAMES;
        }
    else tx_rd = tr;
    SHM.tdm_sai_sr = SAI_Block_B->SR;
    SHM.tdm_spi_sr = SPI4->STATR;
}

/* link test: fill the whole TX ring with the MCU pattern (or silence) */
void TdmLink_TestFill(int on)
{
    for (uint32_t f = 0; f < TDM_FRAMES; f++)
        for (uint32_t s = 0; s < TDM_SLOTS; s++)
            s_tx[f * TDM_SLOTS + s] = on ? (0xC0000000u | s << 24 | f << 8 | 0x3Cu) : 0u;
    SHM.tdm_rx_good = SHM.tdm_rx_bad = 0;
}

/* stop both link directions (MCU side) */
void TdmLink_Stop(void)
{
    SAI_Cmd(SAI_Block_B, DISABLE);
    SAI_DMACmd(SAI_Block_B, DISABLE);
    DMA_Cmd(DMA_TX, DISABLE);
    SAI_FlushFIFO(SAI_Block_B);
    SPI_I2S_DMACmd(SPI4, SPI_I2S_DMAReq_Rx, DISABLE);
    SPI_Cmd(SPI4, DISABLE);
    DMA_Cmd(DMA_RX, DISABLE);
}

/* Sample-rate switch: pause the V3F's UART commands (state != RUNNING), stop the link, let the
 * RP restart its clocks / DAC / ADC / AES ('F'), then the normal start-up handshake. */
void TdmLink_SetRate(uint32_t rate)
{
    SHM.tdm_state = TDM_STARTING;              /* V3F stops its own RP commands */
    TdmLink_Stop();
    rp_send(rate == 96000u ? "F1" : "F0");
    Delay_Ms(300);                             /* RP: AES off 100 ms, link restart, DAC/ADC re-config */
    s_meter_frames = rate / 50u;
    TdmLink_Start();
}

uint32_t *TdmLink_TxRing(void) { return s_tx; }
const uint16_t *TdmLink_RxRing(void) { return s_rx; }

uint32_t TdmLink_TxReadFrame(void)
{
    uint32_t w = TDM_FRAMES * TDM_SLOTS - DMA_GetCurrDataCounter(DMA_TX);
    return (w / TDM_SLOTS) % TDM_FRAMES;
}

uint32_t TdmLink_RxWriteFrame(void)
{
    uint32_t h = TDM_FRAMES * TDM_SLOTS * 2 - DMA_GetCurrDataCounter(DMA_RX);
    return (h / (TDM_SLOTS * 2)) % TDM_FRAMES;
}

/* raw DMA positions for the media clock (mclk.c): RX half-words written / TX words read,
 * modulo the ring; s_epoch +1 per link start (the counters restart) */
uint32_t TdmLink_Epoch(void) { return s_epoch; }
uint32_t TdmLink_RxPosHw(void)
{
    uint32_t h = TDM_FRAMES * TDM_SLOTS * 2 - DMA_GetCurrDataCounter(DMA_RX);
    return h >= TDM_FRAMES * TDM_SLOTS * 2 ? 0 : h;
}
uint32_t TdmLink_TxPosW(void)
{
    uint32_t w = TDM_FRAMES * TDM_SLOTS - DMA_GetCurrDataCounter(DMA_TX);
    return w >= TDM_FRAMES * TDM_SLOTS ? 0 : w;
}
