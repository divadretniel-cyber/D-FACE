/*
 * mclk.c - AES67 media clock (see mclk.h).
 *
 * Frame counters: the TDM DMA positions are only known modulo the ring (128 frames), so each
 * pass of the main loop extends them to 64-bit absolute counts using the elapsed TIM7 time
 * (0.1 ms) to resolve the number of ring wraps. That stays correct even if the main loop
 * stalls for longer than a ring period.
 *
 * Phase measurement (every 100 ms): PTP time T is read right before and after the RX DMA
 * position (retried if the pair is more than 3 us apart). Media time m = T * fs, frame
 * position n; phase error e = n + K - m (Q16 samples, modulo 2^64 arithmetic).
 * PI loop (time constant ~10 s, much slower than the PTP servo, so PTP noise is filtered)
 * -> frequency correction -> Si5351 PLLA numerator b (c = 10^6, nominal 389440, one step =
 * 1 / (35.38944 * 10^6) = 28.26 ppb). The V3F forwards b to the RP ('C' command), which
 * rewrites only the PLLA P1/P2 registers (no PLL reset, no glitch).
 */
#include "debug.h"
#include "mclk.h"
#include "tdm_link.h"
#include "ptp.h"
#include "eth.h"
#include "systime.h"
#include "../../V3F/User/ipc_shared.h"

#define SI_B_NOM    389440
#define SI_STEP_PPB 28.2570
#define RING_HW     (TDM_FRAMES * TDM_SLOTS * 2u)
#define RING_W      (TDM_FRAMES * TDM_SLOTS)
#define MEAS_MS     100u
#define F_LIMIT_PPB 500000.0                 /* +/- 500 ppm: a PC master can be 200 ppm off */

static uint32_t s_epoch = 0xFFFFFFFFu, s_tick_last, s_rxp_last, s_txp_last;
static uint64_t s_rx_hw, s_tx_w;             /* absolute half-words / words */
static uint8_t  s_valid, s_locked, s_steer;
static uint64_t s_K_q, s_Ktx_q;              /* Q16 samples (modulo 2^64) */
static double   s_int;                       /* integral part of the correction, ppb */
static double   s_f;                         /* last correction, ppb */
static int32_t  s_b = SI_B_NOM;
static double   s_e_smp;                     /* last phase error, samples */
static uint32_t s_seq, s_t_meas, s_lock_cnt, s_ptp_steps, s_gm_seq, s_si_sent, s_meas;

static void track(uint32_t rxp, uint32_t txp, uint32_t t)
{
    uint32_t rate = SHM.sample_rate ? SHM.sample_rate : 48000u;
    uint64_t est_f = (uint64_t)(uint32_t)(t - s_tick_last) * rate / 10000u;
    s_tick_last = t;
    int64_t d = (int64_t)((rxp + RING_HW - s_rxp_last) % RING_HW);
    int64_t k = ((int64_t)est_f * 16 - d + RING_HW / 2) / (int64_t)RING_HW;
    if (k < 0) k = 0;
    s_rx_hw += (uint64_t)(d + k * RING_HW);
    s_rxp_last = rxp;
    d = (int64_t)((txp + RING_W - s_txp_last) % RING_W);
    k = ((int64_t)est_f * 8 - d + RING_W / 2) / (int64_t)RING_W;
    if (k < 0) k = 0;
    s_tx_w += (uint64_t)(d + k * RING_W);
    s_txp_last = txp;
}

void Mclk_Init(void)
{
    s_valid = 0;
    s_b = SI_B_NOM;
}

/* The Si5351 follows PTP whenever PTP is locked, also in USB mode (USB follows the device clock
 * anyway), so switching to network audio needs no slow pull-in. on = network audio: a fresh phase
 * acquisition at the switch puts the timestamps exactly on PTP time right away. */
void Mclk_Steer(int on)
{
    if (on && !s_steer) s_valid = 0;
    s_steer = (uint8_t)(on != 0);
}

static void si_request(int32_t b)
{
    if (b == s_b && s_si_sent) return;
    s_b = b;
    s_si_sent = 1;
    SHM.si_b = (uint32_t)b;
    __asm volatile("fence" ::: "memory");
    SHM.si_seq++;
}

static void measure(void)
{
    uint32_t rate = SHM.sample_rate ? SHM.sample_rate : 48000u;
    eth_ts_t a, b;
    uint32_t rxp = 0, txp = 0;
    int ok = 0;
    for (int i = 0; i < 4 && !ok; i++)
    {
        Eth_PtpNow(&a);
        rxp = TdmLink_RxPosHw();
        txp = TdmLink_TxPosW();
        Eth_PtpNow(&b);
        int64_t d = ((int64_t)b.sec - a.sec) * 1000000000ll + ((int64_t)b.ns - a.ns);
        ok = d >= 0 && d < 3000;
    }
    track(rxp, txp, Sys_Ticks());
    if (!ok) return;
    /* midpoint of a and b */
    uint64_t T_ns_frac = ((uint64_t)a.ns + (b.sec != a.sec ? 1000000000ull : 0) + b.ns) / 2;
    uint64_t sec = a.sec + T_ns_frac / 1000000000ull, ns = T_ns_frac % 1000000000ull;
    uint64_t m_q = sec * rate * 65536ull + ns * rate * 65536ull / 1000000000ull;
    uint64_t n_q = s_rx_hw << 12;            /* half-words / 16 * 65536 */
    uint64_t t_q = s_tx_w << 13;             /* words / 8 * 65536 */
    s_meas++;

    if (!s_valid)
    {
        s_K_q = (m_q - n_q + 0x8000u) & ~0xFFFFull;
        s_Ktx_q = (m_q - t_q + 0x8000u) & ~0xFFFFull;
        s_valid = 1;
        /* start the loop at the master's frequency (known from the PTP servo; the Si5351 and HSE
         * crystals agree within ~10 ppm), instead of letting the PI find e.g. -150 ppm in minutes */
        if (Ptp_State() == PTP_SLAVE) s_int = (double)Ptp_FreqPpb();
        s_locked = 0;
        s_lock_cnt = 0;
        s_seq++;
        printf("MCLK: acquired (seq %lu)\r\n", (unsigned long)s_seq);
        return;
    }
    int64_t e_q = (int64_t)(n_q + s_K_q - m_q);
    s_e_smp = (double)e_q / 65536.0;
    if (s_e_smp > 2000.0 || s_e_smp < -2000.0)
    {
        printf("MCLK: phase error %ld samples, re-acquire\r\n", (long)s_e_smp);
        s_valid = 0;
        return;
    }
    double e_ns = s_e_smp * 1e9 / (double)rate;
    double ae = s_e_smp < 0 ? -s_e_smp : s_e_smp;
    if (ae < 2.0) { if (++s_lock_cnt >= 30 && !s_locked) { s_locked = 1; printf("MCLK: locked\r\n"); } }
    else if (ae > 10.0) { if (s_locked) printf("MCLK: unlocked (%ld samples)\r\n", (long)s_e_smp); s_lock_cnt = 0; s_locked = 0; }
    const double T = MEAS_MS / 1000.0, kp = 0.1, ki = 0.0025;   /* time constant ~10 s */
    s_int -= ki * e_ns * T;
    if (s_int > F_LIMIT_PPB) s_int = F_LIMIT_PPB;
    if (s_int < -F_LIMIT_PPB) s_int = -F_LIMIT_PPB;
    double f = s_int - kp * e_ns;
    if (f > F_LIMIT_PPB) f = F_LIMIT_PPB;
    if (f < -F_LIMIT_PPB) f = -F_LIMIT_PPB;
    s_f = f;
    double steps = f / SI_STEP_PPB;
    si_request(SI_B_NOM + (int32_t)(steps < 0 ? steps - 0.5 : steps + 0.5));
}

void Mclk_Poll(void)
{
    uint32_t now = Sys_Ms();
    if (SHM.tdm_state != TDM_RUNNING) { s_valid = 0; return; }
    if (TdmLink_Epoch() != s_epoch)           /* link (re)started: counters restart */
    {
        s_epoch = TdmLink_Epoch();
        s_rx_hw = s_tx_w = 0;
        s_rxp_last = TdmLink_RxPosHw();
        s_txp_last = TdmLink_TxPosW();
        s_rx_hw = s_rxp_last;
        s_tx_w = s_txp_last;
        s_tick_last = Sys_Ticks();
        s_valid = 0;
    }
    if (Ptp_StepCount() != s_ptp_steps || Ptp_GmSeq() != s_gm_seq)
    {
        s_ptp_steps = Ptp_StepCount();
        s_gm_seq = Ptp_GmSeq();
        s_valid = 0;                          /* time base jumped: new K */
    }
    /* acquire only after PTP has been locked for 15 s (a slave of a noisy PC master settles slowly) */
    static uint32_t lock_since;
    static uint8_t lock_was;
    int pl = Ptp_Locked();
    if (pl && !lock_was) lock_since = now;
    lock_was = (uint8_t)pl;
    int ready = pl && (Ptp_State() == PTP_MASTER || s_valid || Sys_Due(now, lock_since + 15000u));
    if (Sys_Due(now, s_t_meas) && ready)
    {
        s_t_meas = now + MEAS_MS;
        measure();
    }
    else track(TdmLink_RxPosHw(), TdmLink_TxPosW(), Sys_Ticks());
}

int Mclk_Valid(void) { return s_valid; }
int Mclk_Locked(void) { return s_valid && s_locked; }
uint32_t Mclk_Seq(void) { return s_seq; }
uint64_t Mclk_RxFrames(void) { return s_rx_hw / 16u; }
uint64_t Mclk_TxFrames(void) { return s_tx_w / 8u; }
uint32_t Mclk_RxMedia(uint64_t n) { return (uint32_t)(n + (s_K_q >> 16)); }
uint32_t Mclk_TxMedia(uint64_t n) { return (uint32_t)(n + (s_Ktx_q >> 16)); }

void Mclk_PrintStatus(void)
{
    uint32_t rate = SHM.sample_rate ? SHM.sample_rate : 48000u;
    printf("MCLK %s%s, steer %u, error %ld ns, corr %ld ppb (int %ld), Si5351 b %ld, %lu meas, rx %lu tx %lu frames\r\n",
           s_valid ? "valid" : "not acquired", s_locked ? " locked" : "", s_steer,
           (long)(s_e_smp * 1e9 / (double)rate), (long)s_f, (long)s_int, (long)s_b, (unsigned long)s_meas,
           (unsigned long)Mclk_RxFrames(), (unsigned long)Mclk_TxFrames());
}
