/* Host test: a built-in cab needed outside a preset switch is built in the background on the TONEX
 * Pedal (OPENRIG_CLICKLESS_BLOCKS, cab_ir.c request_builtin), not inside cab_ir_process. Measured on
 * the pedal before the change: a live CAB 1 model change took the audio block to >= 127 % DSP CPU.
 * Checks: cab_ir_process only starts the build and passes the audio through until it is done; the
 * slices (cab_ir_switch_step) end in exactly the spectra the old synchronous load made; a unit 0
 * request in the middle of a unit 1 build (shared scratch IR) still leaves both right; a CUSTOM
 * block with no IR asks for the Mesa as before; a ready unit convolves at once. */
#define OPENRIG_BOARD_PEDAL 1
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "../../cab_ir.c"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static float ref_re[CAB_POOL_PARTS][CAB_BINS], ref_im[CAB_POOL_PARTS][CAB_BINS];

static fx_block_t cab_block(uint8_t model) {
    fx_block_t b;
    memset(&b, 0, sizeof b);
    b.enabled = 1u;
    b.model = model;
    b.p[0] = 0u;   /* low cut off */
    b.p[1] = 127u; /* high cut off */
    b.p[2] = 64u;
    return b;
}

/* The spectra the old synchronous path makes for unit u (cab_ir_load_builtin), restored after. */
static void reference(int unit, uint8_t model) {
    static cab_engine_t save[CAB_NUM_UNITS];
    static float h_re[CAB_POOL_PARTS][CAB_BINS], h_im[CAB_POOL_PARTS][CAB_BINS];
    memcpy(save, g_cab, sizeof save);
    memcpy(h_re, g_h_re, sizeof h_re);
    memcpy(h_im, g_h_im, sizeof h_im);
    cab_ir_load_builtin(unit, model);
    memcpy(ref_re, g_h_re, sizeof ref_re);
    memcpy(ref_im, g_h_im, sizeof ref_im);
    memcpy(g_cab, save, sizeof save);
    memcpy(g_h_re, h_re, sizeof h_re);
    memcpy(g_h_im, h_im, sizeof h_im);
}

static int same_as_ref(int unit) {
    const cab_engine_t *e = &g_cab[unit];
    for (uint32_t p = e->part0; p < e->part0 + e->nparts; p++)
        for (uint32_t k = 0; k < CAB_BINS; k++)
            if (g_h_re[p][k] != ref_re[p][k] || g_h_im[p][k] != ref_im[p][k]) return 0;
    return 1;
}

/* One audio block through unit u; returns 1 if it came out unchanged (passed through). */
static int block_passes(int unit, const fx_block_t *b) {
    float l[48], r[48], l0[48];
    for (int i = 0; i < 48; i++) l[i] = r[i] = l0[i] = (i == 3) ? 0.5f : 0.01f * (float)(i % 7);
    cab_ir_process(unit, l, r, b);
    return memcmp(l, l0, sizeof l) == 0;
}

static int run_steps(int max) {
    int n = 0;
    while (cab_ir_building() && n < max) { cab_ir_switch_step(); n++; }
    return n;
}

int main(void) {
    cab_ir_init();
    fx_block_t mesa = cab_block(CAB_MODEL_MESA_412_V30), twin = cab_block(CAB_MODEL_TWIN_212);

    CHECK(!block_passes(0, &mesa) && !cab_ir_building(), "the loaded cab convolves at once, no build");

    reference(0, CAB_MODEL_TWIN_212);
    CHECK(block_passes(0, &twin), "a model change passes the block through (no synthesis inside it)");
    CHECK(cab_ir_unit_building(0) && !cab_ir_unit_building(1), "unit 0 builds");
    CHECK(block_passes(0, &twin), "still passing through while it builds");
    int n = run_steps(100);
    CHECK(n >= (int)CAB_SYNTH_PHASES + 2 && !cab_ir_building(), "built in %d slices", n);
    CHECK(g_cab[0].loaded_model == CAB_MODEL_TWIN_212 && same_as_ref(0), "background build == synchronous load");
    CHECK(!block_passes(0, &twin), "then it convolves");
    printf("CAB 1 model change: built in %d background slices, spectra equal to the synchronous load\n", n);

    /* Unit 1 half way through its build, then unit 0 asks for another cab (shared scratch IR). */
    fx_block_t vox = cab_block(CAB_MODEL_VOX_212_BLUE), evh = cab_block(CAB_MODEL_EVH_412);
    (void)block_passes(1, &vox);
    for (uint32_t i = 0; i < CAB_SYNTH_PHASES + 1u; i++) cab_ir_switch_step();
    CHECK(cab_ir_unit_building(1), "unit 1 mid-build");
    (void)block_passes(0, &evh);
    CHECK(cab_ir_unit_building(0) && cab_ir_unit_building(1), "both build");
    run_steps(200);
    reference(0, CAB_MODEL_EVH_412);
    CHECK(same_as_ref(0), "unit 0 right after the interleaved build");
    reference(1, CAB_MODEL_VOX_212_BLUE);
    CHECK(same_as_ref(1), "unit 1 right after restarting its synthesis");
    printf("interleaved builds of both units end right\n");

    /* CUSTOM with no IR uploaded: the Mesa, as cab_ir_process loaded it before. */
    fx_block_t custom = cab_block(CAB_MODEL_CUSTOM);
    CHECK(block_passes(0, &custom) && cab_ir_unit_building(0), "custom without IR asks for the Mesa");
    run_steps(100);
    CHECK(g_cab[0].loaded_model == CAB_MODEL_MESA_412_V30, "Mesa loaded (%u)", g_cab[0].loaded_model);
    CHECK(!block_passes(0, &custom) && !cab_ir_building(), "custom without IR then plays the Mesa");

    /* A long custom IR on CAB 1 (both units' partitions), then a built-in model: normal layout again. */
    static int16_t head[CAB_IR_SAMPLES], tail[CAB_IR_SAMPLES];
    head[0] = 20000;
    cab_ir_load_long(head, tail, 1.0f);
    CHECK(g_long_mode && g_cab[1].nparts == 0u, "long IR layout");
    (void)block_passes(0, &twin);
    run_steps(100);
    reference(0, CAB_MODEL_TWIN_212);
    CHECK(!g_long_mode && g_cab[0].nparts == CAB_NUM_PARTS && g_cab[1].nparts == CAB_NUM_PARTS && same_as_ref(0),
          "built-in after a long IR: normal layout, right spectra");

    printf(fails ? "test_cab_background: %d FAILED\n" : "test_cab_background: ok\n", fails);
    return fails ? 1 : 0;
}
