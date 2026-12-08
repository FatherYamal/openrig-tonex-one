#ifndef TONEX_PEDAL_DUALGAIN_H
#define TONEX_PEDAL_DUALGAIN_H
/* TONEX Pedal: PCM1863 dual-gain input merge, included once by codec_pedal.c (static state).
 * Kept free of hardware access so tests/host/test_dualgain.c can run the same code on the host. */
#include <stdint.h>
#include "codec_pedal.h"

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

#endif /* TONEX_PEDAL_DUALGAIN_H */
