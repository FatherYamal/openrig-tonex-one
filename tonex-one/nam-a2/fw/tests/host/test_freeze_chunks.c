/* Host test: the TONEX Pedal's Audio Freeze copies its 150 ms snapshot over several audio blocks
 * (freeze.c, FREEZE_SNAP_CHUNK), never the whole grain inside one block (uncached SDRAM: that block
 * ran at 127 % CPU on the pedal). Checks, with the Pedal define:
 *   - no block copies more than 480 samples per channel, and the freeze takes hold after 15 blocks;
 *   - the snapshot is exactly the 7200 samples before the trigger block (the One's one-block copy),
 *     although the ring keeps being written while it is copied;
 *   - nothing frozen is heard before the snapshot is complete;
 *   - Latch: a second press before it takes hold cancels it; Momentary: a release cancels it;
 *   - once frozen, the frozen sound sustains, and Latch releases it. */
#define OPENRIG_BOARD_PEDAL 1
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../freeze.c"

int sdram_ok(void) { return 1; }
void *sdram_alloc(size_t n) { return calloc(1, n); }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define HIST 200000
static int16_t g_hist_l[HIST], g_hist_r[HIST];   /* every input sample as the ring stores it */
static uint32_t g_n;
static fx_block_t g_b;

/* One block of a distinct test signal (a slow chirp, never periodic in 150 ms); returns the
 * largest |out - in| (what Freeze added). */
static float block(void) {
    float l[48], r[48], l0[48], r0[48];
    for (int i = 0; i < 48; i++, g_n++) {
        float t = (float)g_n / 48000.0f;
        float x = 0.4f * sinf(2.0f * 3.14159265f * (110.0f + 40.0f * t) * t);
        l[i] = l0[i] = x;
        r[i] = r0[i] = 0.5f * x;
        g_hist_l[g_n] = frz_f_to_q15(x);
        g_hist_r[g_n] = frz_f_to_q15(0.5f * x);
    }
    freeze_process(l, r, &g_b);
    float d = 0.0f;
    for (int i = 0; i < 48; i++) {
        float e = fabsf(l[i] - l0[i]) + fabsf(r[i] - r0[i]);
        if (e > d) d = e;
    }
    return d;
}

static void setup(int momentary) {
    memset(&g_b, 0, sizeof g_b);
    g_b.model = (uint8_t)((FXCAT_FREEZE << 3) | (momentary ? 1u : 0u));
    g_b.enabled = 1;
    g_b.p[0] = 100; g_b.p[1] = 0; g_b.p[2] = 0; g_b.p[3] = 127;
    freeze_set_trigger(0);
    freeze_init();
    g_last_mode = momentary ? 1u : 0u;
    g_n = 0;
    for (int k = 0; k < 400; k++) block();                 /* fill the ring well past its length */
}

int main(void) {
    CHECK(FREEZE_SNAP_CHUNK == 480u && FREEZE_GRAIN_LEN % FREEZE_SNAP_CHUNK == 0u, "Pedal chunk 480 (15 blocks)");
    CHECK((FREEZE_RING_LEN - FREEZE_GRAIN_LEN) / 48u > FREEZE_GRAIN_LEN / FREEZE_SNAP_CHUNK,
          "the ring writer cannot reach an uncopied sample before the copy is done");

    /* Latch: freeze, check the copy pace and the snapshot. */
    setup(0);
    uint32_t trig_n = g_n;                                 /* first sample of the trigger block */
    freeze_set_trigger(1);
    freeze_set_trigger(0);
    int took = -1;
    for (int k = 0; k < 30; k++) {
        uint32_t before = g_snap_fill;
        int was_capturing = g_capturing;
        float d = block();
        if (was_capturing || k == 0) {
            uint32_t copied = g_capturing ? g_snap_fill - before : FREEZE_GRAIN_LEN - before;
            CHECK(copied <= FREEZE_SNAP_CHUNK, "block %d copied %u samples", k, copied);
        }
        if (took < 0 && g_frozen) took = k;
        if (took < 0) CHECK(d == 0.0f, "block %d: frozen sound before the snapshot is complete (%f)", k, d);
    }
    CHECK(took == 14, "freeze took hold in block %d (want 14: the 15th block)", took);
    int same = 1;
    for (uint32_t i = 0; i < FREEZE_GRAIN_LEN; i++) {
        uint32_t src = trig_n - FREEZE_GRAIN_LEN + i;
        if (g_snap_l[i] != g_hist_l[src] || g_snap_r[i] != g_hist_r[src]) { same = 0; printf("first diff at %u\n", i); break; }
    }
    CHECK(same, "snapshot = the 7200 samples before the trigger block");
    float sustain = 0.0f;
    for (int k = 0; k < 100; k++) { float d = block(); if (d > sustain) sustain = d; }
    CHECK(sustain > 0.05f, "frozen sound sustains (%f)", sustain);
    freeze_set_trigger(1);
    freeze_set_trigger(0);
    for (int k = 0; k < 400; k++) block();
    CHECK(!g_frozen && block() < 1e-3f, "Latch press releases it");

    /* Latch: pressed again while the snapshot is still being copied: no freeze. */
    setup(0);
    freeze_set_trigger(1); freeze_set_trigger(0);
    for (int k = 0; k < 5; k++) block();
    freeze_set_trigger(1); freeze_set_trigger(0);
    float heard = 0.0f;
    for (int k = 0; k < 60; k++) { float d = block(); if (d > heard) heard = d; }
    CHECK(!g_frozen && !g_capturing && heard == 0.0f, "Latch double press before it took hold: no freeze");

    /* Momentary: released before it took hold: no freeze; held: freezes after 15 blocks. */
    setup(1);
    freeze_set_trigger(1);
    for (int k = 0; k < 5; k++) block();
    freeze_set_trigger(0);
    heard = 0.0f;
    for (int k = 0; k < 60; k++) { float d = block(); if (d > heard) heard = d; }
    CHECK(!g_frozen && !g_capturing && heard == 0.0f, "Momentary released early: no freeze");
    freeze_set_trigger(1);
    took = -1;
    for (int k = 0; k < 30; k++) { block(); if (took < 0 && g_frozen) took = k; }
    CHECK(took == 14, "Momentary held: froze in block %d", took);
    freeze_set_trigger(0);
    block();
    CHECK(!g_frozen, "Momentary release unfreezes");

    /* Momentary -> mode switch while not pressed cancels a running copy. */
    setup(1);
    freeze_set_trigger(1);
    block();
    freeze_set_trigger(0);
    g_b.model = (uint8_t)(FXCAT_FREEZE << 3);
    block();
    g_b.model = (uint8_t)((FXCAT_FREEZE << 3) | 1u);
    block();
    CHECK(!g_capturing && !g_frozen, "mode switch back to Momentary, not pressed: nothing pending");

    printf(fails ? "test_freeze_chunks: %d FAILED\n" : "test_freeze_chunks: ok\n", fails);
    return fails ? 1 : 0;
}
