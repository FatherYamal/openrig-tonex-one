/* Host test: Audio Freeze without SDRAM passes the signal through untouched (the TONEX Pedal port
 * before SDRAM comes up), and with SDRAM it really freezes (positive control). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../freeze.c"

static int g_sdram;
int sdram_ok(void) { return g_sdram; }
void *sdram_alloc(size_t n) { return g_sdram ? calloc(1, n) : NULL; }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* Plays a 220 Hz tone for `blocks`, then silence for `blocks`; returns the output energy of the
 * silent half and checks the tone half came out unchanged when `dry` is expected. */
static double play(int trigger, int expect_dry) {
    fx_block_t b;
    memset(&b, 0, sizeof b);
    b.model = (uint8_t)(FXCAT_FREEZE << 3);       /* Latch */
    b.enabled = 1;
    b.p[0] = b.p[1] = b.p[2] = b.p[3] = 100;
    double silent_energy = 0.0;
    uint32_t n = 0;
    for (int blk = 0; blk < 800; blk++) {
        float l[48], r[48], l0[48], r0[48];
        for (int i = 0; i < 48; i++, n++) {
            float x = blk < 400 ? 0.5f * sinf(2.0f * 3.14159265f * 220.0f * (float)n / 48000.0f) : 0.0f;
            l[i] = l0[i] = x;
            r[i] = r0[i] = -x;
        }
        if (blk == 300 && trigger) freeze_set_trigger(1);
        if (blk == 302 && trigger) freeze_set_trigger(0);
        freeze_process(l, r, &b);
        for (int i = 0; i < 48; i++) {
            if (expect_dry) CHECK(l[i] == l0[i] && r[i] == r0[i], "block %d sample %d changed", blk, i);
            if (blk >= 400) silent_energy += (double)l[i] * l[i];
        }
        if (expect_dry && fails) break;
    }
    return silent_energy;
}

int main(void) {
    g_sdram = 0;
    freeze_init();
    double e = play(1, 1);
    CHECK(e == 0.0, "no SDRAM: output after the tone stopped %.3f", e);
    printf("no SDRAM: freeze leaves the signal untouched, trigger or not\n");

    g_sdram = 1;
    freeze_init();
    e = play(1, 0);
    CHECK(e > 10.0, "with SDRAM the frozen tone keeps sounding after the input stops (energy %.3f)", e);
    printf("with SDRAM: frozen tone sustains after the input stops (energy %.1f)\n", e);
    printf(fails ? "test_nosdram_freeze: %d FAILED\n" : "test_nosdram_freeze: ok\n", fails);
    return fails ? 1 : 0;
}
