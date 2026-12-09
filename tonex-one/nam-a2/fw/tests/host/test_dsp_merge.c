/* Host test: where upstream v1.4.81..v1.4.83 (v1.3.50 / v1.3.51 firmware) meets the TONEX Pedal port in
 * dsp.c. dsp.c itself is compiled (the Pedal build, OPENRIG_CLICKLESS_BLOCKS); the engines and effects
 * around it are fakes, and anything the tested paths do not reach stays unresolved (run.py links this
 * test with undefined symbols allowed: a call into one of them would crash the test).
 *
 *   1. dsp_background_step: a preset switch first, then a cab build outside a switch (its CAB block
 *      waits silent for it, 6410075), then upstream's late NAM warm-up, then the delay tidy.
 *   2. A NAM block switched on while its engine still warms up (upstream g_late): the clickless
 *      crossfade waits unheard until the engine plays, then fades in. Before, the crossfade ran on the
 *      dry signal and the capture cut in with a step once warm.
 *   3. Feedbacker (upstream v1.3.46) off: its own fade-out, no clickless crossfade first (that cut the
 *      tone, then the fade-out brought it back at full level).
 *   4. The ping's CPU peak (4ae8d9d): the heaviest block and its switch state, reset by each read. */
#define OPENRIG_BOARD_PEDAL 1
#include <math.h>
#include <stdio.h>
#include <string.h>

/* board.h's board_cycles() reads the DWT counter: rename it away, use a fake clock below. */
#define board_cycles hw_board_cycles_unused
#include "../../board.h"
#undef board_cycles
static uint32_t g_fake_cycles;
static uint32_t board_cycles(void) { return g_fake_cycles += 1000u; }

#include "../../dsp.c"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- fakes ---- */
static int g_cab_building, n_cab_steps, n_fx_tidy, n_nam_init;
static uint32_t last_tidy;
int cab_ir_building(void) { return g_cab_building; }
int cab_ir_unit_building(int unit) { (void)unit; return 0; }
int cab_ir_switch_step(void) { n_cab_steps++; return 0; }
int fx_background_step(uint32_t max_samples) { n_fx_tidy++; last_tidy = max_samples; return 0; }
void nam_a2lite_init(nam_a2lite_t *inst, const nam_a2lite_weights_t *w, nam_a2lite_state_t *st) {
    (void)inst; (void)w; (void)st;
    n_nam_init++;
}
/* The capture: the input inverted, so a step from dry to it is obvious. */
void nam_a2lite_process(nam_a2lite_t *inst, const float *const *in, float *const *out, int n) {
    (void)inst;
    for (int i = 0; i < n; i++) out[0][i] = -in[0][i];
}
/* Feedbacker: adds a tone of level amp; on, amp is 1; off, it fades by 0.9 per block. */
static float g_fb_amp, g_fb_ph;
void feedback_process(int slot, float l[48], float r[48], const fx_block_t *b, int on) {
    (void)slot; (void)b;
    if (on) g_fb_amp = 1.0f;
    for (int i = 0; i < 48; i++) {
        float y = 0.3f * g_fb_amp * sinf(g_fb_ph);
        g_fb_ph += 6.2831853f * 660.0f / 48000.0f;
        l[i] += y;
        r[i] += y;
    }
    if (!on) { g_fb_amp *= 0.9f; if (g_fb_amp < 1e-4f) g_fb_amp = 0.0f; }
}
int feedback_ringing(int slot) { (void)slot; return g_fb_amp > 0.0f; }

/* ---- helpers ---- */
static float g_ph;
static void sine_block(float l[DSP_BLOCK_SIZE], float r[DSP_BLOCK_SIZE]) {
    for (int i = 0; i < DSP_BLOCK_SIZE; i++) {
        l[i] = r[i] = 0.5f * sinf(g_ph);
        g_ph += 6.2831853f * 1000.0f / 48000.0f;
    }
}

/* Runs block blk for n audio blocks; returns the largest sample-to-sample jump of the output (the
 * 1 kHz test tone itself moves at most 0.066 per sample) and leaves the last block's output in last. */
static float run_blocks(uint8_t blk, const fx_block_t *fb, int n, float *last_l, float *last_in) {
    static float prev = 0.0f;
    float jump = 0.0f;
    for (int k = 0; k < n; k++) {
        float l[DSP_BLOCK_SIZE], r[DSP_BLOCK_SIZE], env[DSP_BLOCK_SIZE];
        sine_block(l, r);
        if (last_in) memcpy(last_in, l, sizeof l);
        for (int i = 0; i < DSP_BLOCK_SIZE; i++) env[i] = 1.0f;
        int pre = 1;
        run_single_block(blk, l, r, fb, 1u, 1u, env, &pre);
        for (int i = 0; i < DSP_BLOCK_SIZE; i++) {
            float d = fabsf(l[i] - prev);
            if (d > jump) jump = d;
            prev = l[i];
        }
        if (last_l) memcpy(last_l, l, sizeof l);
    }
    return jump;
}

static void test_background_order(void) {
    g_sw_state = SW_IDLE;
    /* a late warm-up job for unit 0 (as late_arm leaves it) and a cab build at once */
    g_late[0].eng = 0u; g_late[0].start = 1u; g_late[0].load = 0u; g_late[0].rem = 0u;
    g_cab_building = 1;
    n_cab_steps = n_fx_tidy = n_nam_init = 0;
    CHECK(dsp_background_step() == 1, "a cab slice counts as work");
    CHECK(n_cab_steps == 1 && n_nam_init == 0 && n_fx_tidy == 0,
          "cab build first: cab %d, nam %d, tidy %d", n_cab_steps, n_nam_init, n_fx_tidy);
    g_cab_building = 0;
    CHECK(dsp_background_step() == 1, "a late NAM slice counts as work");
    CHECK(n_cab_steps == 1 && n_nam_init == 1 && n_fx_tidy == 0,
          "then the late NAM warm-up: cab %d, nam %d, tidy %d", n_cab_steps, n_nam_init, n_fx_tidy);
    g_late[0].eng = NAM_PLAN_NO_ENG;
    (void)dsp_background_step();
    CHECK(n_fx_tidy == 1 && last_tidy == SW_DLY_TIDY_SAMPLES, "nothing else: the delay tidy (%d)", n_fx_tidy);
    /* a preset switch wins over a cab build (its commit builds the cabs itself) */
    g_cab_building = 1;
    g_sw_state = SW_PREWARM;
    g_sw_warm.eng = NAM_PLAN_NO_ENG;
    int before = n_cab_steps;
    (void)dsp_background_step();
    CHECK(n_cab_steps == before, "SW_PREWARM runs before a cab build");
    g_sw_state = SW_IDLE;
    g_cab_building = 0;
    printf("background order: switch, cab build, late NAM warm-up, delay tidy\n");
}

static void test_nam_waits_while_warming(void) {
    fx_block_t nam;
    memset(&nam, 0, sizeof nam);
    nam.enabled = 1u; nam.model = 0u;           /* capture */
    nam.p[0] = 64u; nam.p[1] = 64u; nam.p[2] = 127u; nam.p[3] = 0u;
    g_nam1_eng = 0u;
    g_blk_on[FX_NAM1] = 0.0f;                  /* it was off */
    g_blk_model[FX_NAM1] = 0u;
    g_blk_prime[FX_NAM1] = 0u;
    g_late[0].eng = 0u;                        /* its engine warms in the background */
    float out[DSP_BLOCK_SIZE], in[DSP_BLOCK_SIZE];
    (void)run_blocks(FX_NAM1, &nam, 20, out, in);
    float diff = 0.0f;
    for (int i = 0; i < DSP_BLOCK_SIZE; i++) diff = fmaxf(diff, fabsf(out[i] - in[i]));
    CHECK(g_blk_on[FX_NAM1] == 0.0f, "waits unheard while warming (g_blk_on %.3f)", g_blk_on[FX_NAM1]);
    CHECK(diff < 1e-6f, "passes the guitar on dry meanwhile (%.6f)", diff);
    g_late[0].eng = NAM_PLAN_NO_ENG;           /* warm: it plays from the next block */
    float jump = run_blocks(FX_NAM1, &nam, 12, out, in);
    CHECK(g_blk_on[FX_NAM1] == 1.0f, "faded in once warm (g_blk_on %.3f)", g_blk_on[FX_NAM1]);
    CHECK(jump < 0.15f, "no step when the capture comes in (largest jump %.3f)", jump);
    float corr = 0.0f;
    for (int i = 0; i < DSP_BLOCK_SIZE; i++) corr += out[i] * in[i];
    CHECK(corr < 0.0f, "the capture (the fake inverts) is heard after the fade (%.3f)", corr);
    printf("NAM switched on while warming: waits dry, then fades in (largest jump %.3f)\n", jump);
}

static void test_feedbacker_off(void) {
    fx_block_t fb;
    memset(&fb, 0, sizeof fb);
    fb.enabled = 1u;
    fb.model = (uint8_t)(FXCAT_FEEDBACK << 3);
    uint8_t blk = FX_MOD2;
    g_blk_on[blk] = 1.0f;
    g_blk_model[blk] = fb.model;
    g_blk_prime[blk] = 0u;
    (void)run_blocks(blk, &fb, 10, NULL, NULL);
    fb.enabled = 0u;
    /* the tone's level (output minus guitar) per block may only go down once it is off */
    float prev_lvl = 1.0f, rise = 0.0f, jump = 0.0f;
    for (int k = 0; k < 60; k++) {
        float out[DSP_BLOCK_SIZE], in[DSP_BLOCK_SIZE], lvl = 0.0f;
        float j = run_blocks(blk, &fb, 1, out, in);
        if (j > jump) jump = j;
        for (int i = 0; i < DSP_BLOCK_SIZE; i++) lvl = fmaxf(lvl, fabsf(out[i] - in[i]));
        if (lvl - prev_lvl > rise) rise = lvl - prev_lvl;
        prev_lvl = lvl;
    }
    CHECK(rise < 0.01f, "Feedbacker off: its tone never comes back up (rise %.3f)", rise);
    CHECK(jump < 0.15f, "Feedbacker off: no step (largest jump %.3f)", jump);
    CHECK(g_fb_amp < 0.01f, "Feedbacker off: its tone faded out (%.3f)", g_fb_amp);
    printf("Feedbacker off: fades out on its own (largest jump %.3f)\n", jump);
}

static void test_cpu_peak(void) {
    uint8_t sw = 99u;
    (void)dsp_take_cpu_peak(&sw);
    g_sw_state = SW_IDLE;     cpu_note(240000u);    /* 40 % */
    g_sw_state = SW_FADEIN;   cpu_note(540000u);    /* 90 % in the fade-in */
    g_sw_state = SW_IDLE;     cpu_note(300000u);
    CHECK(g_dsp.cpu_pct_x10 == 500u, "cpu_pct is the last block (%u)", (unsigned)g_dsp.cpu_pct_x10);
    uint32_t pk = dsp_take_cpu_peak(&sw);
    CHECK(pk == 900u && sw == SW_FADEIN, "peak 90.0 %% in SW_FADEIN (%u, state %u)", (unsigned)pk, sw);
    CHECK(dsp_take_cpu_peak(&sw) == 0u, "a read resets the peak");
    printf("CPU peak: heaviest block and its switch state, reset by each read\n");
}

int main(void) {
    test_background_order();
    test_nam_waits_while_warming();
    test_feedbacker_off();
    test_cpu_peak();
    if (fails) { printf("test_dsp_merge: %d FAILED\n", fails); return 1; }
    printf("test_dsp_merge: all passed\n");
    return 0;
}
