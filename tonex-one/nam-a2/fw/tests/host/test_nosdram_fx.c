/* Host test: the delay's time curve with and without SDRAM (fx.c dly_time_ms), the numbers the app's
 * delay labels and tempo sync must use. The TONEX Pedal port without SDRAM plays 40..435 ms (Slapback
 * 35..150 ms); with SDRAM (the One, or a Pedal `--sdram` build that came up) 20..2000 ms.
 * The app mirrors these in app/src/tonex.rs (apply_tempo_sync_all: 40.0 / 395.0, delay_p0_for_ms_sdram)
 * and views/tonex.rs; tests/host/run.py checks those constants are still there. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "../../fx.c"

int sdram_ok(void) { return 0; }
void *sdram_alloc(size_t n) { (void)n; return NULL; }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static float ms_at(uint8_t sub, uint8_t p0) {
    fx_block_t b;
    memset(&b, 0, sizeof b);
    b.model = (uint8_t)((FX_DELAY << 3) | sub);
    b.p[0] = p0;
    return dly_time_ms(&b);
}

int main(void) {
    g_dly_sdram_ok = 0u;                       /* what fx_init leaves when sdram_ok() == 0 */
    CHECK(fabsf(ms_at(0, 0) - 40.0f) < 0.01f && fabsf(ms_at(0, 127) - 435.0f) < 0.01f,
          "no SDRAM: %.1f..%.1f ms", ms_at(0, 0), ms_at(0, 127));
    CHECK(fabsf(ms_at(5, 0) - 35.0f) < 0.01f && fabsf(ms_at(5, 127) - 150.0f) < 0.01f, "slapback");
    /* The app's inverse (tempo sync without SDRAM): p = round((ms - 40) / 395 * 127). */
    for (int ms = 40; ms <= 435; ms++) {
        int p = (int)lroundf((ms - 40.0f) / 395.0f * 127.0f);
        CHECK(fabsf(ms_at(0, (uint8_t)p) - (float)ms) <= 395.0f / 127.0f / 2.0f + 0.01f, "sync %d ms -> p %d", ms, p);
    }
    for (int p = 1; p < 128; p++) CHECK(ms_at(0, (uint8_t)p) > ms_at(0, (uint8_t)(p - 1)), "monotonic at %d", p);
    printf("no SDRAM: 40..435 ms, slapback 35..150 ms, app tempo-sync inverse within half a step\n");

    g_dly_sdram_ok = 1u;
    CHECK(fabsf(ms_at(0, 0) - 20.0f) < 0.01f && fabsf(ms_at(0, 127) - 2000.0f) < 0.5f,
          "SDRAM: %.1f..%.1f ms", ms_at(0, 0), ms_at(0, 127));
    CHECK(fabsf(ms_at(5, 127) - 150.0f) < 0.01f, "slapback ignores SDRAM");
    printf("SDRAM: 20..2000 ms\n");
    printf(fails ? "test_nosdram_fx: %d FAILED\n" : "test_nosdram_fx: ok\n", fails);
    return fails ? 1 : 0;
}
