/* Host test of the TONEX Pedal dual-gain input merge (pedal_dualgain.h, the code codec_pedal.c runs).
 *
 *   cc -std=c11 -O2 -Wall -Wextra -I../.. test_dualgain.c -lm -o test_dualgain && ./test_dualgain
 *   (or: python3 tests/host/run.py from fw/)
 *
 * Model of the PCM1863 input as measured on the Pedal (TONEX-PEDAL-SELVITYS.md, "Kahden gainin yhdistäminen"):
 *   L = x + nL           low-gain channel, 24-bit
 *   R = clip(G*x + nR)   high-gain channel, G = 10.949 (+20.8 dB), clips at full scale
 * The merge must: calibrate G from quiet playing; give exactly R (delayed 32) while R stays below -2 dBFS;
 * reach full L*G weight before a clipped R sample leaves the delay line; and return to R afterwards. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pedal_dualgain.h"

static int g_fail;
#define CHECK(cond, ...) do { if (!(cond)) { g_fail++; printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
    printf(__VA_ARGS__); printf("\n"); } } while (0)

#define FS     8388608.0                 /* 2^23 */
#define FS_MAX 8388607
#define G_TRUE 10.949

static uint32_t rng = 12345u;
static double noise(double rms) {        /* uniform, scaled to the given rms */
    rng = rng * 1664525u + 1013904223u;
    return ((double)(rng >> 8) / 16777216.0 - 0.5) * rms * 3.4641016;
}
static int32_t clip24(double v) {
    if (v > FS_MAX) return FS_MAX;
    if (v < -FS_MAX - 1) return -FS_MAX - 1;
    return (int32_t)lrint(v);
}

/* Guitar-ish test signal: two partials with a decaying envelope per "pluck". amp = peak of x in L units. */
static double pluck(uint32_t n, double amp, double period_s) {
    double t = n / 48000.0, ph = fmod(t, period_s);
    double env = exp(-ph * 3.0);
    return amp * env * (0.7 * sin(2 * M_PI * 110.0 * t) + 0.3 * sin(2 * M_PI * 330.0 * t + 0.4));
}

typedef struct { int32_t l, r; double x; } frame_t;
static frame_t mk(double x) {
    frame_t f = { clip24(x + noise(60.0)), clip24(G_TRUE * x + noise(400.0)), x };
    return f;
}

static void test_solve_edges(void) {
    printf("solve edge cases\n");
    dg_reset();
    dg_slr = 0; dg_sll = 0;
    CHECK(dg_solve() == DG_G_DEF, "empty sums -> default");
    dg_slr = -1000; dg_sll = 100;
    CHECK(dg_solve() == DG_G_DEF, "negative correlation -> default");
    dg_slr = 100LL * 25; dg_sll = 100;                     /* G = 25 > 20 */
    CHECK(dg_solve() == DG_G_DEF, "G above range -> default");
    dg_slr = 100LL * 4; dg_sll = 100;                      /* G = 4 < 5 */
    CHECK(dg_solve() == DG_G_DEF, "G below range -> default");
    /* Largest sums the calibration can reach: 144000 qualifying samples, |R| < -3 dBFS, |L| at its max. */
    double l = DG_CAL_RMAX / G_TRUE, r = DG_CAL_RMAX;
    dg_slr = (int64_t)(144000.0 * l * r); dg_sll = (uint64_t)(144000.0 * l * l);
    int32_t g = dg_solve();
    CHECK(fabs(g / 65536.0 - G_TRUE) < 0.002, "max sums: G %.5f", g / 65536.0);
    for (double gt = 5.5; gt < 19.9; gt += 0.37) {         /* exactness of the 32-bit division over the range */
        dg_slr = (int64_t)(gt * 1e12); dg_sll = (uint64_t)1e12;
        g = dg_solve();
        CHECK(fabs(g / 65536.0 - gt) < gt * 1e-4, "G %.3f solved as %.5f", gt, g / 65536.0);
    }
}

static void test_silence(void) {
    printf("silence: output is R delayed by %u, no switching, G stays default\n", DG_DLY);
    dg_reset();
    int32_t hist[DG_DLY] = { 0 };
    for (uint32_t n = 0; n < 10u * 48000u; n++) {
        frame_t f = mk(0.0);
        int32_t out = dg_frame(f.l, f.r);
        int32_t want = hist[n % DG_DLY];
        hist[n % DG_DLY] = f.r;
        if (out != want) { CHECK(0, "frame %u: out %d != delayed R %d", n, out, want); break; }
    }
    CHECK(!g_dg.calibrated && g_dg.gain_q16 == DG_G_DEF, "not calibrated, G default");
    CHECK(g_dg.switches == 0 && g_dg.l_frames == 0, "no switching (%u, %u)", g_dg.switches, g_dg.l_frames);
}

/* Quiet playing (R peaks -6 dBFS) then loud playing (R would reach +9 dBFS). */
static void test_play(void) {
    printf("quiet then loud playing\n");
    dg_reset();
    enum { N_QUIET = 5 * 48000, N_LOUD = 6 * 48000 };
    double xq = 0.5 * FS / G_TRUE, xl = 2.8 * FS / G_TRUE;
    frame_t hist[DG_DLY];
    memset(hist, 0, sizeof hist);
    double err2 = 0, sig2 = 0, max_rel_err = 0;
    uint32_t clipped_out = 0, clipped_in = 0, exact_r = 0, quiet_frames = 0;
    double max_derr = 0, prev_err = 0;
    for (uint32_t n = 0; n < N_QUIET + N_LOUD; n++) {
        double x = n < N_QUIET ? pluck(n, xq, 0.5) : pluck(n, xl, 0.75);
        frame_t f = mk(x);
        int32_t out = dg_frame(f.l, f.r);
        frame_t d = hist[n % DG_DLY];                       /* the frame `out` belongs to */
        hist[n % DG_DLY] = f;
        if (n < DG_DLY) continue;
        double ref = G_TRUE * d.x;                          /* ideal merged value, R scale */
        if (n < N_QUIET) {
            quiet_frames++;
            if (out == d.r) exact_r++;
        } else {
            double e = out - ref;
            err2 += e * e; sig2 += ref * ref;
            if (fabs(ref) > 0.05 * FS) {
                double rel = fabs(e) / fabs(ref);
                if (rel > max_rel_err) max_rel_err = rel;
            }
            if (d.r >= FS_MAX || d.r <= -FS_MAX - 1) {
                clipped_in++;
                if (fabs(out - (double)d.r) < 1.0) clipped_out++;   /* a clipped R reached the output */
            }
            if (fabs(e - prev_err) > max_derr) max_derr = fabs(e - prev_err);   /* a seam shows as an error step */
        }
        prev_err = out - ref;
    }
    double snr = 10 * log10(sig2 / (err2 > 0 ? err2 : 1e-9));
    printf("  G %.4f (true %.3f), cal samples %u, switches %u, L frames %u\n", g_dg.gain_q16 / 65536.0, G_TRUE,
           g_dg.cal_samples, g_dg.switches, g_dg.l_frames);
    printf("  quiet: %u/%u frames exactly R; loud: error %.1f dB below signal, max rel error %.3f %%,\n"
           "  %u clipped R frames, %u of them reached the output; largest error step %.0f LSB (%.1f dBFS)\n",
           exact_r, quiet_frames, snr, 100 * max_rel_err, clipped_in, clipped_out, max_derr, 20 * log10(max_derr / FS));
    CHECK(g_dg.calibrated, "calibrated after quiet playing");
    CHECK(fabs(g_dg.gain_q16 / 65536.0 - G_TRUE) < 0.01 * G_TRUE, "G within 1 %%");
    CHECK(exact_r == quiet_frames, "quiet playing passes R through untouched");
    CHECK(clipped_in > 1000, "test really clips R (%u)", clipped_in);
    CHECK(clipped_out == 0, "no clipped R sample reaches the output");
    CHECK(snr > 40.0, "merged error %.1f dB below signal", snr);
    CHECK(max_derr < FS / 316.0, "no step at the seams (error step below -50 dBFS)");
}

/* After loud playing stops, the output must go back to exactly R once hold + crossfade have passed. */
static void test_release(void) {
    printf("release back to R after %u frames hold\n", DG_REL);
    dg_reset();
    g_dg.gain_q16 = (int32_t)lrint(G_TRUE * 65536); g_dg.calibrated = 1;
    for (uint32_t n = 0; n < 4800; n++) { frame_t f = mk(pluck(n, 2.0 * FS / G_TRUE, 1.0)); (void)dg_frame(f.l, f.r); }
    int32_t hist[DG_DLY] = { 0 };
    uint32_t first_exact = 0, n;
    for (n = 0; n < 10000; n++) {
        frame_t f = mk(pluck(n, 0.3 * FS / G_TRUE, 1.0));
        int32_t out = dg_frame(f.l, f.r);
        int32_t want = hist[n % DG_DLY];
        hist[n % DG_DLY] = f.r;
        if (n >= DG_DLY && out == want && dg_w == 0) { if (!first_exact) first_exact = n; }
        else first_exact = 0;
    }
    printf("  exact R from frame %u on\n", first_exact);
    CHECK(first_exact > 0 && first_exact <= DG_REL + DG_XF + DG_DLY + 1, "back to R within hold + fade (%u)", first_exact);
}

static void test_recal(void) {
    printf("recalibration forgets G\n");
    dg_reset();
    for (uint32_t n = 0; n < 4 * 48000; n++) { frame_t f = mk(pluck(n, 0.5 * FS / G_TRUE, 0.5)); (void)dg_frame(f.l, f.r); }
    CHECK(g_dg.calibrated, "calibrated");
    dg_reset();
    CHECK(!g_dg.calibrated && g_dg.gain_q16 == DG_G_DEF && g_dg.cal_samples == 0 && dg_slr == 0 && dg_sll == 0,
          "reset clears the calibration");
    /* Calibration must not finish before 3 s, even with plenty of qualifying samples. */
    for (uint32_t n = 0; n < DG_CAL_FR - 1; n++) { frame_t f = mk(pluck(n, 0.5 * FS / G_TRUE, 0.5)); (void)dg_frame(f.l, f.r); }
    CHECK(!g_dg.calibrated, "not calibrated before 3 s");
    frame_t f = mk(pluck(DG_CAL_FR, 0.5 * FS / G_TRUE, 0.5)); (void)dg_frame(f.l, f.r);
    CHECK(g_dg.calibrated, "calibrated at 3 s");
}

/* Full-scale square on both channels for a long time: nothing overflows, output stays bounded by G * FS. */
static void test_extremes(void) {
    printf("full-scale abuse\n");
    dg_reset();
    double maxo = 0;
    for (uint32_t n = 0; n < 20u * 48000u; n++) {
        int32_t v = (n / 37u) & 1u ? FS_MAX : -FS_MAX - 1;
        int32_t out = dg_frame(v, v);
        if (fabs((double)out) > maxo) maxo = fabs((double)out);
    }
    CHECK(maxo <= (DG_G_MAX / 65536.0) * FS + 1, "output %.0f bounded", maxo);
    CHECK(g_dg.gain_q16 >= DG_G_MIN && g_dg.gain_q16 <= DG_G_MAX, "G in range (%d)", g_dg.gain_q16);
}

int main(void) {
    test_solve_edges();
    test_silence();
    test_play();
    test_release();
    test_recal();
    test_extremes();
    printf(g_fail ? "\n%d check(s) FAILED\n" : "\nall dual-gain checks passed\n", g_fail);
    return g_fail ? 1 : 0;
}
