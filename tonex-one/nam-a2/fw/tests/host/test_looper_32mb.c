/* Host test: the looper on the TONEX Pedal's 32 MB SDRAM (sdram_pedal.c layout: first 64 KB unused,
 * then the delay lines, Freeze and NAM align as dsp_init allocates them, then the looper), and with
 * no SDRAM at all (not ready, audio untouched). */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../looper.c"

#define SDRAM_BYTES (32u << 20)
static unsigned char *g_sdram;
static size_t g_sd_used;
static int g_up;
int sdram_ok(void) { return g_up; }
size_t sdram_bytes_free(void) { return g_up ? SDRAM_BYTES - g_sd_used : 0u; }
void *sdram_alloc(size_t n) {
    if (!g_up || g_sd_used + n > SDRAM_BYTES) return NULL;
    void *p = g_sdram + g_sd_used;
    g_sd_used += (n + 31u) & ~(size_t)31u;
    return p;
}
void usb_midi_send_sysex(const uint8_t *d, int n) { (void)d; (void)n; }
void board_led_color_idx(int led, uint8_t c) { (void)led; (void)c; }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void) {
    g_sdram = calloc(1, SDRAM_BYTES);
    if (!g_sdram) return 2;

    g_up = 0;
    looper_init();
    CHECK(!looper_ready(), "no SDRAM: looper must not be ready");
    float l = 0.3f, r = -0.3f;
    looper_stomp_press(1000u);
    looper_stomp_release(5u);
    for (int i = 0; i < 48000; i++) { l = 0.3f; r = -0.3f; looper_sample(&l, &r); }
    CHECK(l == 0.3f && r == -0.3f, "no SDRAM: audio changed (%f %f)", l, r);
    printf("no SDRAM: looper not ready, audio untouched\n");

    g_up = 1;
    g_sd_used = 0x10000u;                                  /* sdram_pedal.c leaves the first 64 KB */
    g_sd_used += 2u * 2u * 96128u * sizeof(int16_t);       /* fx.c: 2 instances x L/R delay lines */
    g_sd_used += 2u * 8192u * 2u + 2u * 7200u * 2u;        /* freeze.c */
    g_sd_used += 2u * 2048u * sizeof(float);               /* dsp.c NAM align */
    looper_init();
    CHECK(looper_ready(), "32 MB: looper ready");
    double secs = (double)g_pool_frames / 48000.0;
    CHECK(secs >= 160.0, "32 MB: %.1f s of loop memory", secs);
    CHECK(g_sd_used <= SDRAM_BYTES - 0x10000u, "the top 64 KB stays free for the SysEx 0x09 march");
    printf("32 MB: %.1f s of stereo loop memory (the One's 16 MB: about 82 s)\n", secs);
    printf(fails ? "test_looper_32mb: %d FAILED\n" : "test_looper_32mb: ok\n", fails);
    free(g_sdram);
    return fails ? 1 : 0;
}
