/* Host test: the input into a Delay / Reverb line turns on and off over FX_ONOFF_RAMP_SAMPLES (fx.c,
 * in_slew), so switching the block off (Trails on: input_en 1 -> 0) or Bypass leaves no step in the
 * echoes. Measured on the TONEX Pedal before the fix (probe/switch_click.py): Delay off was a click
 * 14 dB above the waveform's own third difference, ~0.8 s after the switch (in the echo).
 *
 * A steady 200 Hz tone with harmonics (240 samples a period) runs through the delay; the input is switched off at a
 * block boundary and on again later; the dry tone keeps passing, as it does in the chain. The measure is the third difference
 * |y[n+2] - 3y[n+1] + 3y[n] - y[n-1]| over the whole run against its largest value in steady
 * playing: a step in the echo stands out by ~10 dB or more, a 5 ms ramp stays within it. */
#define OPENRIG_CLICKLESS_BLOCKS 1 /* the Pedal build sets it through OPENRIG_BOARD_PEDAL */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../fx.c"

int sdram_ok(void) { return 1; }
void *sdram_alloc(size_t n) { return calloc(1, n); }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define BLOCKS 1500 /* 1.5 s */
static float out_l[BLOCKS * 48];

/* Third-difference peak over [from, to) of out_l. */
static float d3_peak(int from, int to) {
    float m = 0.0f;
    for (int n = from; n < to; n++) {
        float d = fabsf(out_l[n + 2] - 3.0f * out_l[n + 1] + 3.0f * out_l[n] - out_l[n - 1]);
        if (d > m) m = d;
    }
    return m;
}

typedef void (*proc_fn)(int, float *, float *, const fx_block_t *, int);

/* Runs the tone with input_en off over [off_blk, on_blk); returns the switch peak re steady in dB. */
static float run(proc_fn proc, const fx_block_t *b, int off_blk, int on_blk) {
    float l[48], r[48];
    for (int k = 0; k < BLOCKS; k++) {
        for (int i = 0; i < 48; i++) {
            int n = k * 48 + i;
            float x = 0.0f; /* 200 Hz with harmonics to 4 kHz (1/h), like a driven guitar */
            for (int h = 1; h <= 20; h++) x += sinf(2.0f * 3.14159265f * (float)(h * (n % 240)) / 240.0f) / (float)h;
            l[i] = r[i] = 0.15f * x;
        }
        int en = (k < off_blk || k >= on_blk) ? 1 : 0;
        proc(0, l, r, b, en);
        memcpy(&out_l[k * 48], l, sizeof l);
    }
    /* steady: the last 0.25 s before the switch (the line full, the tone running) */
    float steady = d3_peak((off_blk - 250) * 48, off_blk * 48 - 4);
    float sw = d3_peak(off_blk * 48 - 4, BLOCKS * 48 - 3);
    return 20.0f * log10f(sw / steady);
}

int main(void) {
    for (int k = 0; k < FX_TIME_INSTANCES; k++) {
        g_dly_sdram_l[k] = calloc(DELAY_SDRAM_SAMPLES, sizeof(int16_t));
        g_dly_sdram_r[k] = calloc(DELAY_SDRAM_SAMPLES, sizeof(int16_t));
        g_rev[k].t = calloc(1, sizeof(rev_tank_t));
    }
    g_dly_sdram_ok = 1u;
    dly_layout_reset();
    fx_set_time_fx_level(1.0f);

    /* Delay: Digital, ~300 ms, little feedback, mix up. Off at block 600 (0.6 s), on at 1100. */
    fx_block_t d = { 1, 2u, { 18, 20, 120, 100 } };
    fx_set_delay_needs(fx_delay_need(&d, 0), 0u);
    float dly_db = run(fx_process_delay_trails, &d, 600, 1100);
    printf("delay: input off and on again, third-difference peak %+.1f dB re steady playing\n", dly_db);
    CHECK(dly_db < 4.0f, "delay input switch leaves a step in the echo (%+.1f dB)", dly_db);

    /* Reverb: Hall, long, mix up. Its input stops at block 600. */
    fx_block_t v = { 1, 0u, { 100, 60, 120, 96 } };
    float rev_db = run(fx_process_reverb_trails, &v, 600, 1100);
    printf("reverb: input off and on again, third-difference peak %+.1f dB re steady playing\n", rev_db);
    CHECK(rev_db < 4.0f, "reverb input switch leaves a step in the tail (%+.1f dB)", rev_db);

    printf(fails ? "test_onoff_ramp: %d FAILED\n" : "test_onoff_ramp: ok\n", fails);
    return fails ? 1 : 0;
}
