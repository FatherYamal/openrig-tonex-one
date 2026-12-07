/* TONEX Pedal codec driver: same API as codec.h (the One's codec.c), for the Pedal's TI PCM1863 ADC.
 * Build it INSTEAD of codec.c for the Pedal. Not in build_and_boot.py yet: the rest of the Pedal port
 * (board.c pins, UI behind the RT1011 front board) does not exist, and the One's board.c drives One pins.
 *
 * Hardware, all found and checked on a real Pedal with RAM test programs (TONEX-PEDAL-SELVITYS.md,
 * probe/fw/audcap.c, dualgain.c, passthru.c):
 *   SAI1 RX master, I2S 2 x 32-bit, 48 kHz:  B0_13 ALT3 SAI1_MCLK 12.288 MHz, B0_14 ALT3 RX_SYNC (LRCK),
 *     B0_15 ALT3 RX_BCLK 3.072 MHz, B1_00 ALT3 RX_DATA00 (PCM1863 DOUT). Same SAI1 pads as the One.
 *   PCM1863 at I2C 0x4A, bit-banged open-drain on B0_04 (SCL) / B0_05 (SDA), external pull-ups.
 *     Slave mode with its reset defaults; only the input select changes: 0x06 = 0x07 = 0x41 (VIN1).
 *   The guitar reaches VIN1 through two analog paths: L = low gain, R = high gain (~+20.8 dB).
 *   SAI1 TX synchronous on B1_01 -> PCM1789 DAC (plays with its reset defaults, no control bus needed).
 *   Analog output: B0_00 HIGH releases the output; LOW or floating = muted (probe/floatstep.py with the
 *     microphone detector, 2026-12-08: the tone is audible exactly while B0_00 is HIGH). B1_09 HIGH
 *     switches on a ~3.25 V rail (AD_B1_04 follows it); it was HIGH in every probe run, so it is raised
 *     too (not tested without it).
 *
 * Input: dual-gain merge in codec_read_48 (tested on the Pedal, probe/fw/dualgain.c):
 *   - output = R delayed 32 samples; a look-ahead on the undelayed R crossfades over 32 samples to L*G
 *     when |R| > -2 dBFS, holds 50 ms after the last hot sample, then crossfades back to R;
 *   - G = sum(L*R)/sum(L*L) by least squares over samples with |R| < -3 dBFS and |L| > -36 dBFS, integer
 *     math. Calibration ends once >= 3 s have passed and >= 24000 samples qualified (the guitar has been
 *     played); until then G = 10.5. Measured: G = 10.949, seam error -34 dB re signal, no step, no lag.
 *   - dg_frame() works in R scale (1.0 = R full scale, up to ~G when R would clip); codec_read_48 rescales
 *     it by PEDAL_FS_REF so that 1.0 = L (low-gain) full scale, the hardware clip point.
 *     Both out_l and out_r carry the merged mono signal (dsp.c averages them).
 */
#include "codec.h"
#include "codec_pedal.h"
#include "board.h"
#include <stddef.h>

extern void *memset(void *dst, int c, size_t n);

#define REG32(a) (*(volatile uint32_t *)(a))

/* SAI1 */
#define SAI1 0x40384000u
#define TCSR (SAI1 + 0x08u)
#define TCR1 (SAI1 + 0x0Cu)
#define TCR2 (SAI1 + 0x10u)
#define TCR3 (SAI1 + 0x14u)
#define TCR4 (SAI1 + 0x18u)
#define TCR5 (SAI1 + 0x1Cu)
#define TDR0 (SAI1 + 0x20u)
#define TFR0 (SAI1 + 0x40u)
#define TMR  (SAI1 + 0x60u)
#define RCSR (SAI1 + 0x88u)
#define RCR1 (SAI1 + 0x8Cu)
#define RCR2 (SAI1 + 0x90u)
#define RCR3 (SAI1 + 0x94u)
#define RCR4 (SAI1 + 0x98u)
#define RCR5 (SAI1 + 0x9Cu)
#define RDR0 (SAI1 + 0xA0u)
#define RFR0 (SAI1 + 0xC0u)
#define RMR  (SAI1 + 0xE0u)
#define CSR_FEF  (1u << 18)
#define CSR_SEF  (1u << 19)
#define CSR_FRIE (1u << 8)

/* IOMUXC pads by index (EMC 0-41, AD_B0 42-57, AD_B1 58-73, B0 74-89, B1 90-105) */
#define PAD_MUX(i) (0x401F8014u + 4u * (i))
#define PAD_CTL(i) (0x401F8204u + 4u * (i))
#define PAD_B0_04 78u
#define PAD_B0_05 79u
#define PAD_B0_13 87u
#define PAD_B0_14 88u
#define PAD_B0_15 89u
#define PAD_B1_00 90u
#define PAD_B1_01 91u
#define SAI1_MCLK_SELECT_INPUT     0x401F858Cu
#define SAI1_RX_BCLK_SELECT_INPUT  0x401F8590u
#define SAI1_RX_DATA0_SELECT_INPUT 0x401F8594u
#define SAI1_RX_SYNC_SELECT_INPUT  0x401F85A4u
#define IOMUXC_GPR1 0x400AC004u

/* GPIO2 (B0_xx = GPIO2_IOxx; board.c keeps GPR26-29 = 0, i.e. normal GPIO, not fast GPIO7) */
#define GPIO2_DR_   0x401BC000u
#define GPIO2_GDIR_ 0x401BC004u
#define GPIO2_PSR_  0x401BC008u

/* Clocks */
#define PLL_AUDIO       0x400D8070u
#define PLL_AUDIO_NUM   0x400D8080u
#define PLL_AUDIO_DENOM 0x400D8090u
#define ANALOG_MISC2    0x400D8170u
#define CCM_CSCMR1      0x400FC01Cu
#define CCM_CS1CDR      0x400FC028u
#define CCM_CCGR5       0x400FC07Cu

/* NVIC / SCB */
#define SCB_VTOR_REG   (*(volatile uint32_t *)0xE000ED08u)
#define NVIC_ISER1_REG (*(volatile uint32_t *)0xE000E104u)
#define NVIC_ICER1_REG (*(volatile uint32_t *)0xE000E184u)
#define NVIC_ICPR1_REG (*(volatile uint32_t *)0xE000E284u)
#define NVIC_IPR_BASE  ((volatile uint8_t  *)0xE000E400u)
#define IRQ_SAI1_NUM   56u

#define PCM1863_ADDR 0x4Au

#define HW_RING_FRAMES 256u
#define HW_RING_MASK   (HW_RING_FRAMES - 1u)

static uint32_t g_vtor[176] __attribute__((section(".dtcm"), aligned(1024)));

/* Raw 24-bit ADC samples (sign-extended): L = low gain path, R = high gain path */
static int32_t  g_hw_rx_l[HW_RING_FRAMES] __attribute__((section(".dtcm")));
static int32_t  g_hw_rx_r[HW_RING_FRAMES] __attribute__((section(".dtcm")));
static volatile uint32_t g_hw_rx_wr __attribute__((section(".dtcm")));
static volatile uint32_t g_hw_rx_rd __attribute__((section(".dtcm")));

static int32_t  g_hw_tx_l[HW_RING_FRAMES] __attribute__((section(".dtcm")));
static int32_t  g_hw_tx_r[HW_RING_FRAMES] __attribute__((section(".dtcm")));
static volatile uint32_t g_hw_tx_wr __attribute__((section(".dtcm")));
static volatile uint32_t g_hw_tx_rd __attribute__((section(".dtcm")));

static codec_stats_t g_cstats __attribute__((section(".dtcm")));
static uint32_t g_rx_word __attribute__((section(".dtcm")));
static int32_t  g_rx_left __attribute__((section(".dtcm")));
static volatile uint8_t g_test_tone_mode;
static uint32_t g_wr_phase;
static volatile int32_t g_tx_vol_q15 = 0x8000;

/* 1-pole DC blocker on the merged signal */
static float g_dc_x1 = 0.0f, g_dc_y1 = 0.0f;

/* ---------------- dual-gain merge (integer, 24-bit sample domain) ---------------- */
#define DG_DLY      32u                     /* look-ahead delay = crossfade length */
#define DG_XF       32
#define DG_THR      6663000                 /* -2.0 dBFS of 2^23 */
#define DG_REL      2400u                   /* 50 ms hold at 48 kHz */
#define DG_CAL_FR   144000u                 /* calibrate at least 3 s */
#define DG_CAL_MIN  24000u                  /* ... and until this many samples qualified */
#define DG_CAL_RMAX 5940000                 /* |R| < -3 dBFS */
#define DG_CAL_LMIN 133000                  /* |L| > -36 dBFS */
#define DG_G_DEF    688128                  /* 10.5 in Q16 */
#define DG_G_MIN    (5 * 65536)
#define DG_G_MAX    (20 * 65536)

static int32_t  dg_dl[DG_DLY], dg_dr[DG_DLY];
static uint32_t dg_di, dg_hold, dg_cal_fr;
static int32_t  dg_w;
static int64_t  dg_slr;
static uint64_t dg_sll;
static volatile uint8_t dg_recal;
static codec_dualgain_t g_dg;

static inline uint32_t iabs32(int32_t x) { return x < 0 ? (uint32_t)(-(int64_t)x) : (uint32_t)x; }

static void dg_reset(void) {
    for (uint32_t i = 0; i < DG_DLY; i++) dg_dl[i] = dg_dr[i] = 0;
    dg_di = dg_hold = dg_cal_fr = 0; dg_w = 0;
    dg_slr = 0; dg_sll = 0;
    g_dg.gain_q16 = DG_G_DEF; g_dg.cal_samples = 0; g_dg.calibrated = 0;
    g_dg.switches = 0; g_dg.l_frames = 0;
}

/* G = sum(L*R) / sum(L*L) in Q16 with 32-bit division only (normalise both sums first). */
static int32_t dg_solve(void) {
    if (dg_slr <= 0 || dg_sll == 0) return DG_G_DEF;
    uint64_t num = (uint64_t)dg_slr, den = dg_sll;
    while (den >= (1u << 15) || num >= (1ull << 31)) { den >>= 1; num >>= 1; }
    if (den == 0) return DG_G_DEF;
    uint32_t n = (uint32_t)num, d = (uint32_t)den;
    uint32_t q = n / d, r = n - q * d;
    if (q >= 32768u) return DG_G_DEF;
    int32_t g = (int32_t)((q << 16) + (r << 16) / d);
    return (g < DG_G_MIN || g > DG_G_MAX) ? DG_G_DEF : g;
}

/* One frame in (raw L, R), merged sample out (R scale, 24-bit domain, may exceed 2^23). */
static inline int32_t dg_frame(int32_t l, int32_t r) {
    if (!g_dg.calibrated) {
        if (iabs32(r) < (uint32_t)DG_CAL_RMAX && iabs32(l) > (uint32_t)DG_CAL_LMIN && dg_hold == 0u) {
            dg_slr += (int64_t)l * r;
            dg_sll += (uint64_t)((int64_t)l * l);
            g_dg.cal_samples++;
        }
        if (++dg_cal_fr >= DG_CAL_FR && g_dg.cal_samples >= DG_CAL_MIN) {
            int32_t g = dg_solve();
            g_dg.gain_q16 = g;
            g_dg.calibrated = 1u;
        }
    }
    if (iabs32(r) > (uint32_t)DG_THR) { if (dg_hold == 0u) g_dg.switches++; dg_hold = DG_REL; }
    else if (dg_hold) dg_hold--;
    int32_t tgt = dg_hold ? DG_XF : 0;
    if (dg_w < tgt) dg_w++; else if (dg_w > tgt) dg_w--;

    int32_t ld = dg_dl[dg_di], rd = dg_dr[dg_di];
    dg_dl[dg_di] = l; dg_dr[dg_di] = r; dg_di = (dg_di + 1u) & (DG_DLY - 1u);

    if (dg_w == 0) return rd;
    g_dg.l_frames++;
    int32_t gl = (int32_t)(((int64_t)ld * g_dg.gain_q16) >> 16);
    return rd + (int32_t)(((int64_t)(gl - rd) * dg_w) >> 5);
}

const codec_dualgain_t *codec_pedal_dualgain(void) { return &g_dg; }
void codec_pedal_recalibrate(void) { dg_recal = 1u; }

/* ---------------- bit-banged I2C on B0_04 (SCL) / B0_05 (SDA), open drain ---------------- */
static void delay_us(uint32_t us) {
    uint32_t s = board_cycles();
    uint32_t c = us * 600u;
    while ((uint32_t)(board_cycles() - s) < c) __asm__ volatile("nop");
}
static inline void scl_hi(void) { REG32(GPIO2_GDIR_) &= ~(1u << 4); }
static inline void scl_lo(void) { REG32(GPIO2_DR_) &= ~(1u << 4); REG32(GPIO2_GDIR_) |= (1u << 4); }
static inline void sda_hi(void) { REG32(GPIO2_GDIR_) &= ~(1u << 5); }
static inline void sda_lo(void) { REG32(GPIO2_DR_) &= ~(1u << 5); REG32(GPIO2_GDIR_) |= (1u << 5); }
static inline int  sda_rd(void) { return (REG32(GPIO2_PSR_) >> 5) & 1u; }
static inline void bbd(void)    { delay_us(5); }

static void i2c_pins_init(void) {
    const uint32_t PAD_I2C = (1u << 16) | (1u << 11) | (1u << 3);  /* HYS, open drain, weakest drive */
    scl_hi(); sda_hi();
    REG32(PAD_MUX(PAD_B0_04)) = 0x15u; REG32(PAD_CTL(PAD_B0_04)) = PAD_I2C;
    REG32(PAD_MUX(PAD_B0_05)) = 0x15u; REG32(PAD_CTL(PAD_B0_05)) = PAD_I2C;
    delay_us(50);
    /* bus recovery: 9 clocks with SDA released, then STOP */
    for (int i = 0; i < 9; i++) { scl_lo(); bbd(); scl_hi(); bbd(); }
    sda_lo(); bbd(); scl_hi(); bbd(); sda_hi(); bbd();
}

static int i2c_write_byte(uint8_t byte) {
    for (int i = 7; i >= 0; i--) {
        if ((byte >> i) & 1u) sda_hi(); else sda_lo();
        bbd(); scl_hi(); bbd(); scl_lo(); bbd();
    }
    sda_hi(); bbd(); scl_hi(); bbd();
    int nack = sda_rd();
    scl_lo(); bbd();
    return nack ? 0 : 1;
}

static int i2c_write_reg(uint8_t addr7, uint8_t reg, uint8_t val) {
    sda_hi(); scl_hi(); bbd();
    sda_lo(); bbd(); scl_lo(); bbd();
    int ok = i2c_write_byte((uint8_t)(addr7 << 1)) && i2c_write_byte(reg) && i2c_write_byte(val);
    sda_lo(); bbd(); scl_hi(); bbd(); sda_hi(); bbd();
    return ok;
}

static int i2c_read_reg(uint8_t addr7, uint8_t reg, uint8_t *val_out) {
    sda_hi(); scl_hi(); bbd();
    sda_lo(); bbd(); scl_lo(); bbd();
    if (!i2c_write_byte((uint8_t)(addr7 << 1)) || !i2c_write_byte(reg)) {
        sda_lo(); bbd(); scl_hi(); bbd(); sda_hi(); bbd();
        return 0;
    }
    sda_hi(); bbd(); scl_hi(); bbd();
    sda_lo(); bbd(); scl_lo(); bbd();
    if (!i2c_write_byte((uint8_t)((addr7 << 1) | 1u))) {
        sda_lo(); bbd(); scl_hi(); bbd(); sda_hi(); bbd();
        return 0;
    }
    uint8_t v = 0;
    sda_hi();
    for (int i = 7; i >= 0; i--) {
        bbd(); scl_hi(); bbd();
        if (sda_rd()) v |= (uint8_t)(1u << i);
        scl_lo();
    }
    sda_hi(); bbd(); scl_hi(); bbd(); scl_lo(); bbd();
    sda_lo(); bbd(); scl_hi(); bbd(); sda_hi(); bbd();
    if (val_out) *val_out = v;
    return 1;
}

/* ---------------- SAI1 ---------------- */
static void default_isr(void) {}

/* 440 Hz triangle, ~0.75 FS (test tone modes 1/2) */
static inline int32_t next_tri_440(uint32_t *phase_ptr) {
    uint32_t ph = *phase_ptr + 39370534u;
    *phase_ptr = ph;
    int32_t tri = (int32_t)(ph >> 1);
    if (ph & 0x80000000u) tri = 0x7FFFFFFF - tri;
    tri -= 0x20000000;
    return (tri >> 1) * 3;
}

static inline int32_t tx_scale(int32_t s) {
    return (int32_t)(((int64_t)s * (int64_t)g_tx_vol_q15) >> 15);
}

__attribute__((section(".itcm")))
static void sai1_isr(void) {
    g_cstats.isr_count++;
    uint32_t rcsr = REG32(RCSR);
    g_cstats.last_rcsr = rcsr;
    if (rcsr & (CSR_FEF | CSR_SEF)) REG32(RCSR) = (rcsr & 0xFFE3FFFFu) | CSR_FEF | CSR_SEF;
    uint32_t tcsr = REG32(TCSR);
    g_cstats.last_tcsr = tcsr;
    if (tcsr & (CSR_FEF | CSR_SEF)) REG32(TCSR) = (tcsr & 0xFFE3FFFFu) | CSR_FEF | CSR_SEF;

    /* RX: I2S 2 x 32-bit words per frame, first word = L (low gain), second = R (high gain) */
    for (;;) {
        uint32_t fr = REG32(RFR0);
        if (((fr >> 16) & 0x3Fu) == (fr & 0x3Fu)) break;
        int32_t x = (int32_t)REG32(RDR0) >> 8;          /* 24-bit, MSB-aligned */
        if ((g_rx_word++ & 1u) == 0u) { g_rx_left = x; continue; }
        int32_t l = g_rx_left, r = x;
        int32_t al = l < 0 ? -l : l, ar = r < 0 ? -r : r;
        if (al > g_cstats.last_adc_l_pk) g_cstats.last_adc_l_pk = al;
        if (ar > g_cstats.last_adc_r_pk) g_cstats.last_adc_r_pk = ar;
        uint32_t wr = g_hw_rx_wr;
        if ((uint32_t)(wr - g_hw_rx_rd) < HW_RING_FRAMES) {
            uint32_t idx = wr & HW_RING_MASK;
            g_hw_rx_l[idx] = l;
            g_hw_rx_r[idx] = r;
            g_hw_rx_wr = wr + 1u;
        } else {
            g_cstats.rx_overruns++;
        }
        g_cstats.rx_frames++;
    }

    /* TX: refill in 2-word frames (L first) */
    for (int iter = 0; iter < 8; iter++) {
        uint32_t tfr = REG32(TFR0);
        uint32_t used = ((tfr >> 16) - tfr) & 0x3Fu;
        if (used > 24u) break;
        int32_t sl = 0, sr = 0;
        uint32_t rd = g_hw_tx_rd;
        if (g_hw_tx_wr != rd) {
            uint32_t idx = rd & HW_RING_MASK;
            sl = g_hw_tx_l[idx];
            sr = g_hw_tx_r[idx];
            g_hw_tx_rd = rd + 1u;
        } else {
            g_cstats.tx_underruns++;
        }
        REG32(TDR0) = (uint32_t)sl;
        REG32(TDR0) = (uint32_t)sr;
        g_cstats.tx_frames++;
    }
}

static void out_ctl_init(void);
int codec_init(void) {
    memset(&g_cstats, 0, sizeof(g_cstats));
    g_hw_rx_wr = g_hw_rx_rd = 0;
    g_hw_tx_wr = g_hw_tx_rd = 0;
    g_rx_word = 0; g_rx_left = 0;
    g_dc_x1 = g_dc_y1 = 0.0f;
    dg_recal = 0u;
    dg_reset();
    out_ctl_init();

    /* 1. Audio PLL4 786.432 MHz -> SAI1 root /4 /16 = 12.288 MHz MCLK on B0_13 */
    REG32(PLL_AUDIO_NUM) = 768u;
    REG32(PLL_AUDIO_DENOM) = 1000u;
    REG32(ANALOG_MISC2) &= ~((1u << 15) | (1u << 23));
    REG32(PLL_AUDIO) = (1u << 13) | (2u << 19) | 32u;           /* ENABLE, POST_DIV /1, DIV 32 */
    for (int t = 0; t < 200000; t++) {
        if (REG32(PLL_AUDIO) & (1u << 31)) { g_cstats.pll_locked = 1u; break; }
    }
    REG32(CCM_CSCMR1) = (REG32(CCM_CSCMR1) & ~(3u << 10)) | (2u << 10);  /* SAI1_CLK_SEL = PLL4 */
    REG32(CCM_CS1CDR) = (REG32(CCM_CS1CDR) & ~0x1FFu) | (3u << 6) | 15u;
    REG32(CCM_CCGR5) |= (3u << 18);                                       /* SAI1 clock gate */
    REG32(IOMUXC_GPR1) = (REG32(IOMUXC_GPR1) & ~7u) | (1u << 19);         /* MCLK1 = SAI1, MCLK out */

    /* 2. SAI1 RX master (I2S, 2 x 32 bit, BCLK = MCLK/4), TX synchronous on B1_01 */
    REG32(TCSR) = 0; REG32(RCSR) = 0;
    REG32(TCSR) = (1u << 24) | (1u << 25); REG32(RCSR) = (1u << 24) | (1u << 25);
    REG32(TCSR) = 0; REG32(RCSR) = 0;
    REG32(RCR1) = 7u;                                            /* FRF at 8 words = 4 frames */
    REG32(RCR2) = (0u << 30) | (1u << 26) | (1u << 25) | (1u << 24) | 1u;    /* async, MCLK1, BCP, BCD, DIV=1 */
    REG32(RCR3) = (1u << 16);
    REG32(RCR4) = (1u << 28) | (1u << 16) | (31u << 8) | (1u << 4) | (1u << 3) | (1u << 1) | (1u << 0);
    REG32(RCR5) = (31u << 24) | (31u << 16) | (31u << 8);
    REG32(RMR) = 0;
    REG32(TCR1) = 16u;
    REG32(TCR2) = (1u << 30) | (1u << 25);                       /* sync with RX, BCP */
    REG32(TCR3) = (1u << 16);
    REG32(TCR4) = (1u << 28) | (1u << 16) | (31u << 8) | (1u << 4) | (1u << 3) | (1u << 1);
    REG32(TCR5) = (31u << 24) | (31u << 16) | (31u << 8);
    REG32(TMR) = 0;

    REG32(SAI1_MCLK_SELECT_INPUT) = 2u;
    REG32(SAI1_RX_SYNC_SELECT_INPUT) = 2u;
    REG32(SAI1_RX_BCLK_SELECT_INPUT) = 2u;
    REG32(SAI1_RX_DATA0_SELECT_INPUT) = 2u;
    const uint32_t PAD_CLK = (1u << 16) | (2u << 6) | (4u << 3);
    REG32(PAD_CTL(PAD_B0_13)) = PAD_CLK; REG32(PAD_MUX(PAD_B0_13)) = 0x13u;
    REG32(PAD_CTL(PAD_B0_14)) = PAD_CLK; REG32(PAD_MUX(PAD_B0_14)) = 0x13u;
    REG32(PAD_CTL(PAD_B0_15)) = PAD_CLK; REG32(PAD_MUX(PAD_B0_15)) = 0x13u;
    REG32(PAD_CTL(PAD_B1_00)) = (1u << 16) | (1u << 12); REG32(PAD_MUX(PAD_B1_00)) = 0x13u;
    REG32(PAD_CTL(PAD_B1_01)) = PAD_CLK; REG32(PAD_MUX(PAD_B1_01)) = 0x03u;

    /* 3. Vector table + IRQ, then start the clocks (the PCM1863 detects them and powers up) */
    __asm__ volatile("cpsid i" ::: "memory");
    memset(g_hw_tx_l, 0, sizeof(g_hw_tx_l));
    memset(g_hw_tx_r, 0, sizeof(g_hw_tx_r));
    g_vtor[0] = 0x2003FF00u;
    for (int i = 1; i < 16; i++) g_vtor[i] = (uint32_t)default_isr;
    for (int i = 2; i <= 6; i++) g_vtor[i] = (uint32_t)board_fault_isr;
    for (int i = 16; i < 176; i++) g_vtor[i] = (uint32_t)board_unexpected_isr;
    g_vtor[16 + IRQ_SAI1_NUM] = (uint32_t)sai1_isr;
    SCB_VTOR_REG = (uint32_t)g_vtor;
    __asm__ volatile("dsb\nisb" ::: "memory");
    for (int i = 0; i < 16; i++) REG32(TDR0) = 0u;
    REG32(TCSR) = (1u << 31);                                    /* TE (sync to RX) */
    REG32(RCSR) = (1u << 31) | (1u << 28) | CSR_FRIE;            /* RE + BCE + FIFO request IRQ */
    NVIC_ICPR1_REG = (1u << (IRQ_SAI1_NUM - 32u));
    NVIC_IPR_BASE[IRQ_SAI1_NUM] = 0x20u;
    NVIC_ISER1_REG = (1u << (IRQ_SAI1_NUM - 32u));
    __asm__ volatile("cpsie i" ::: "memory");

    /* 4. PCM1863: wait for clock detection, then select VIN1 on both channels */
    i2c_pins_init();
    board_delay_ms(200);
    int ok = 1;
    ok &= i2c_write_reg(PCM1863_ADDR, 0x06, 0x41);
    ok &= i2c_write_reg(PCM1863_ADDR, 0x07, 0x41);
    g_cstats.i2c_ok = (uint32_t)ok;
    board_delay_ms(500);                                         /* input switch settles */

    __asm__ volatile("cpsid i" ::: "memory");
    g_hw_rx_rd = g_hw_rx_wr;
    g_hw_tx_wr = g_hw_tx_rd + 96u;                               /* 2 ms silence cushion */
    g_cstats.rx_overruns = 0;
    g_cstats.tx_underruns = 0;
    g_cstats.last_adc_l_pk = 0;
    g_cstats.last_adc_r_pk = 0;
    __asm__ volatile("cpsie i" ::: "memory");
    return ok;
}

/* Output control pads: weakest push-pull, as driven in the probe runs. */
#define PAD_B0_00    74u                 /* GPIO2_IO00: output release, HIGH = playing, LOW/floating = muted */
#define PAD_B1_09    99u                 /* GPIO2_IO25: switched ~3.25 V rail enable */
static void out_ctl_init(void) {         /* muted, rail on */
    REG32(PAD_MUX(PAD_B0_00)) = 0x15u; REG32(PAD_CTL(PAD_B0_00)) = (1u << 16) | (1u << 3);
    REG32(GPIO2_DR_) &= ~(1u << 0); REG32(GPIO2_GDIR_) |= (1u << 0);
    REG32(PAD_MUX(PAD_B1_09)) = 0x15u; REG32(PAD_CTL(PAD_B1_09)) = (1u << 16) | (1u << 3);
    REG32(GPIO2_DR_) |= (1u << 25); REG32(GPIO2_GDIR_) |= (1u << 25);
}

void codec_unmute(void) { REG32(GPIO2_DR_) |= (1u << 0); }

uint32_t codec_rx_available(void) {
    return g_hw_rx_wr - g_hw_rx_rd;
}

/* The One splits the editor's input trim (dsp_set_input_trim_cc, -15..+15 dB) into an AK4619 analog preamp
 * step (-6..+9 dB in 3 dB steps) and a digital remainder. The PCM1863 path has its own fixed dual-gain
 * setup, so the step is applied digitally in codec_read_48 instead; otherwise only the +-1.5 dB remainder
 * of the trim would reach the DSP. */
static const float ADC_STEP_LIN[6] = { 0.50118723f, 0.70794578f, 1.0f, 1.41253754f, 1.99526231f, 2.81838293f };
static volatile float g_adc_step_lin = 1.0f;
void codec_set_adc_gain_step(uint8_t step) { g_adc_step_lin = ADC_STEP_LIN[step > 5u ? 5u : step]; }

/* Input reference level. dg_frame() returns the merged signal in units of the HIGH-gain channel (R), which
 * clips ~20.8 dB below the LOW-gain channel (L): hard strumming measured +13 dBFS on that scale (2026-12-08,
 * bypass, USB return). The DSP chain (NAM level, gate thresholds) is tuned for the One, where 1.0 is the
 * point the ADC clips. So 1.0 is put at the Pedal's real clip point, the low-gain channel's full scale:
 * divide by the nominal gain ratio of the two paths (10.95 = +20.8 dB). Hard strumming then peaks near
 * -8 dBFS; the editor's input trim (+-15 dB) works around that. */
#define PEDAL_FS_REF (1.0f / 10.95f)

void codec_read_48(float out_l[48], float out_r[48]) {
    const float SCALE = g_adc_step_lin * (PEDAL_FS_REF / 8388608.0f);   /* low-gain full scale -> 1.0, x preamp step */
    if (dg_recal) { dg_recal = 0u; dg_reset(); }
    uint32_t avail = g_hw_rx_wr - g_hw_rx_rd;
    if (avail > 144u) g_hw_rx_rd = g_hw_rx_wr - 48u;

    float x1 = g_dc_x1, y1 = g_dc_y1;
    for (int i = 0; i < 48; i++) {
        uint32_t rd = g_hw_rx_rd;
        int32_t l = 0, r = 0;
        if (g_hw_rx_wr != rd) {
            uint32_t idx = rd & HW_RING_MASK;
            l = g_hw_rx_l[idx];
            r = g_hw_rx_r[idx];
            g_hw_rx_rd = rd + 1u;
        }
        float f = (float)dg_frame(l, r) * SCALE;
        float y = f - x1 + 0.998f * y1;                 /* gentle DC blocker, as codec.c */
        x1 = f; y1 = y;
        out_l[i] = y;
        out_r[i] = y;
    }
    g_dc_x1 = x1; g_dc_y1 = y1;
}

static inline int32_t float_to_i32_dac(float x) {
    if (x > 0.999f)  x = 0.999f;
    if (x < -0.999f) x = -0.999f;
    return (int32_t)(x * 2147000000.0f);
}

void codec_write_48(const float in_l[48], const float in_r[48]) {
    uint32_t wr = g_hw_tx_wr;
    uint32_t used = wr - g_hw_tx_rd;
    if (used < 16u) {
        for (int k = 0; k < 48; k++) {
            uint32_t idx = wr & HW_RING_MASK;
            g_hw_tx_l[idx] = 0; g_hw_tx_r[idx] = 0;
            wr++;
        }
        __asm__ volatile("dmb" ::: "memory");
        g_hw_tx_wr = wr;
        used = wr - g_hw_tx_rd;
    }
    if (used + 48u >= HW_RING_FRAMES) return;
    for (int i = 0; i < 48; i++) {
        uint32_t idx = wr & HW_RING_MASK;
        if (g_test_tone_mode == 1u || g_test_tone_mode == 2u) {
            int32_t tri = next_tri_440(&g_wr_phase);
            if (g_test_tone_mode == 1u) tri >>= 2;
            tri = tx_scale(tri);
            g_hw_tx_l[idx] = tri; g_hw_tx_r[idx] = tri;
        } else {
            g_hw_tx_l[idx] = float_to_i32_dac(in_l[i]);
            g_hw_tx_r[idx] = float_to_i32_dac(in_r[i]);
        }
        wr++;
    }
    __asm__ volatile("dmb" ::: "memory");
    g_hw_tx_wr = wr;
}

uint32_t codec_tx_buffered(void) { return g_hw_tx_wr - g_hw_tx_rd; }

/* Only modes 0-2 (ring tones from codec_write_48) are implemented on the Pedal. */
void codec_set_test_tone(uint8_t mode) { g_test_tone_mode = mode; }

void codec_set_tx_volume(float v) {
    if (v < 0.0f) v = 0.0f;
    if (v > 1.0f) v = 1.0f;
    g_tx_vol_q15 = (int32_t)(v * 32768.0f + 0.5f);
}

/* PCM1789 control interface not found yet (not on the B0_04/05 I2C bus): no-op. */
void codec_set_hp_boost_steps(uint8_t steps) { (void)steps; }

/* The One's analog preamp step has no Pedal equivalent yet: the two fixed analog paths plus the
 * dual-gain merge already cover the range. Left as a no-op so persisted settings stay harmless. */

int codec_i2c_write(uint8_t reg, uint8_t val) { return i2c_write_reg(PCM1863_ADDR, reg, val); }
int codec_i2c_read(uint8_t reg, uint8_t *val_out) { return i2c_read_reg(PCM1863_ADDR, reg, val_out); }

void codec_reset_adc_peaks(void) {
    g_cstats.last_adc_l_pk = 0;
    g_cstats.last_adc_r_pk = 0;
}

/* The Pedal's codec I2C (B0_04/05) is not shared with FlexSPI; only the IRQ is paused, as on the One. */
void codec_pause_for_flash(void) {
    __asm__ volatile("cpsid i" ::: "memory");
    NVIC_ICER1_REG = (1u << (IRQ_SAI1_NUM - 32u));
    __asm__ volatile("cpsie i" ::: "memory");
}

void codec_resume_after_flash(void) {
    __asm__ volatile("cpsid i" ::: "memory");
    NVIC_ISER1_REG = (1u << (IRQ_SAI1_NUM - 32u));
    __asm__ volatile("cpsie i" ::: "memory");
}

void codec_restore_i2c_pins(void) {}

void codec_shutdown(void) {
    __asm__ volatile("cpsid i" ::: "memory");
    NVIC_ICER1_REG = (1u << (IRQ_SAI1_NUM - 32u));
    REG32(GPIO2_DR_) &= ~(1u << 0);                              /* mute before the clocks stop */
    REG32(TCSR) = 0;
    REG32(RCSR) = 0;
    scl_hi(); sda_hi();
}

const codec_stats_t *codec_stats(void) { return &g_cstats; }
