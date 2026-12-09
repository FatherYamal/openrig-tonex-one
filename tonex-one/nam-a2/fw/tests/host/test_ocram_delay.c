/* Host test: the OCRAM delay line without SDRAM (fx.c g_ocr_lo / g_ocr_hi, ocr_grow, ocr_tidy), the
 * TONEX Pedal's installed build. Up to v1.3.45 the shared line counted as all dirty, so a preset
 * switch that started a delay cleared up to 84 KB of OCRAM inside an audio block (a DSP CPU spike
 * >= 90 % on the showcase setlist). Checks:
 *  - after a full reset or a finished tidy, starting a delay clears nothing inside the block;
 *  - no old echo is ever left in what an instance gains (random walk against a reference);
 *  - the background tidy leaves everything outside the two playing rings silent.
 * The line's buffers sit at a device address on the pedal: the test points them at host memory. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../fx.c"

int sdram_ok(void) { return 0; }
void *sdram_alloc(size_t n) { (void)n; return NULL; }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define L DELAY_MAX_SAMPLES
static int16_t line_l[L], line_r[L];

/* What fx_reset_state does at its end without SDRAM: the OCRAM block is cleared, then the layout. */
static void full_reset(void) {
    memset(line_l, 0, sizeof line_l);
    memset(line_r, 0, sizeof line_r);
    g_dly_sdram_ok = 0u;
    dly_layout_reset();
    for (int k = 0; k < FX_TIME_INSTANCES; k++) { g_dly[k].buf_l = line_l; g_dly[k].buf_r = line_r; }
}

/* Line position of instance k's ring sample i. */
static uint32_t pos(int k, uint32_t i) { return (uint32_t)(g_dly[k].anchor + g_dly[k].dir * (int32_t)i); }

/* Plays instance k: writes echoes over its whole ring. */
static void play(int k, int16_t v) {
    for (uint32_t i = 0; i < g_dly[k].len; i++) { line_l[pos(k, i)] = v; line_r[pos(k, i)] = (int16_t)-v; }
}

static uint32_t loud(uint32_t from, uint32_t to) {
    uint32_t n = 0;
    for (uint32_t a = from; a < to; a++) n += (line_l[a] != 0) + (line_r[a] != 0);
    return n;
}

static void tidy_all(void) {
    for (int guard = 0; guard < 10000 && fx_background_step(4096u); guard++) {}
}

static uint32_t samples_for_ms(float ms) { return (uint32_t)(ms * 48.0f) + DLY_MARGIN; }

static void test_start_after_reset_clears_nothing(void) {
    full_reset();
    /* a marker the grow would wipe if it cleared: the record says the line is silent */
    for (uint32_t a = 0; a < L; a++) line_l[a] = 7;
    fx_set_delay_needs(samples_for_ms(276.0f), 0u);          /* showcase slot 1: Crisp Digital, p0 76 */
    CHECK(loud(0, L) == L, "a grow after a full reset cleared %u samples", L - loud(0, L));
    CHECK(g_ocr_lo == g_dly[0].len && g_ocr_hi == L, "record lo %u hi %u", g_ocr_lo, g_ocr_hi);
    printf("after a full reset a delay starts without clearing\n");
}

static void test_off_tidy_on_clears_nothing(void) {
    full_reset();
    fx_set_delay_needs(samples_for_ms(400.0f), 0u);
    play(0, 1000);
    fx_set_delay_needs(0u, 0u);                              /* preset without a delay */
    CHECK(fx_background_step(4096u) == 1, "tidy has work");
    tidy_all();
    CHECK(loud(0, L) == 0u && g_ocr_lo == 0u, "tidied: loud %u lo %u", loud(0, L), g_ocr_lo);
    for (uint32_t a = 0; a < L; a++) line_r[a] = 7;
    fx_set_delay_needs(samples_for_ms(276.0f), samples_for_ms(150.0f));
    CHECK(loud(0, L) == L, "a grow over tidied memory cleared %u samples", L - loud(0, L));
    printf("a delay switched off is tidied in the background; the next start clears nothing\n");
}

static void test_grow_into_other_instances_echoes(void) {
    full_reset();
    fx_set_delay_needs(0u, samples_for_ms(400.0f));          /* B takes most of the line, from the top */
    play(1, 2000);
    fx_set_delay_needs(samples_for_ms(400.0f), 0u);          /* A grows where B's echoes are, no tidy */
    uint32_t n0 = g_dly[0].len;
    CHECK(loud(0, n0) == 0u, "A gained %u old samples of B", loud(0, n0));
    printf("growing over the other instance's echoes clears them\n");
}

/* Random walk: needs, playing, partial tidies and resets. Whatever an instance gains is silent. */
static void test_random_walk(void) {
    uint32_t seed = 12345u;
    full_reset();
    for (int step = 0; step < 20000; step++) {
        seed = seed * 1103515245u + 12345u;
        uint32_t r = seed >> 8;
        switch (r % 6u) {
        case 0: case 1: {
            uint32_t n0 = (r >> 4) % 3u ? ((r >> 6) % (L + 2000u)) : 0u;
            uint32_t n1 = (r >> 5) % 3u ? ((r >> 17) % (L + 2000u)) : 0u;
            uint32_t old_len[2] = { g_dly[0].len, g_dly[1].len };
            fx_set_delay_needs(n0, n1);
            for (int k = 0; k < 2; k++) {
                for (uint32_t i = old_len[k]; i < g_dly[k].len; i++) {
                    uint32_t a = pos(k, i);
                    if (line_l[a] || line_r[a]) {
                        CHECK(0, "step %d: inst %d gained an old echo at %u", step, k, a);
                        return;
                    }
                }
            }
            CHECK(g_dly[0].len + g_dly[1].len <= L, "overlap");
            break;
        }
        case 2: case 3:
            play(0, (int16_t)(1 + step % 100));
            play(1, (int16_t)(101 + step % 100));
            break;
        case 4:
            for (uint32_t t = (r >> 4) % 4u; t > 0u; t--) (void)fx_background_step(1000u + (r % 3000u));
            break;
        default:
            if ((r >> 4) % 8u == 0u) full_reset();
            break;
        }
        CHECK(g_ocr_lo <= g_ocr_hi && g_dly[0].len <= g_ocr_lo && g_ocr_hi <= L - g_dly[1].len,
              "step %d: record lo %u hi %u lens %u %u", step, g_ocr_lo, g_ocr_hi, g_dly[0].len, g_dly[1].len);
        if (loud(g_ocr_lo, g_ocr_hi) != 0u) {
            CHECK(0, "step %d: [%u, %u) said silent holds %u samples", step, g_ocr_lo, g_ocr_hi, loud(g_ocr_lo, g_ocr_hi));
            return;
        }
        if (fails) return;
    }
    tidy_all();
    CHECK(loud(g_dly[0].len, L - g_dly[1].len) == 0u, "after the tidy the free middle is silent");
    printf("random walk (20000 steps): no old echo gained, the record never says silent wrongly\n");
}

int main(void) {
    test_start_after_reset_clears_nothing();
    test_off_tidy_on_clears_nothing();
    test_grow_into_other_instances_echoes();
    test_random_walk();
    printf(fails ? "test_ocram_delay: %d FAILED\n" : "test_ocram_delay: ok\n", fails);
    return fails ? 1 : 0;
}
