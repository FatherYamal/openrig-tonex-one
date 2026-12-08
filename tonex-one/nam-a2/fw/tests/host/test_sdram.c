/* Host test: the TONEX Pedal SDRAM boot self-test (pedal_sdram_test.h, the code sdram_pedal.c runs)
 * against memory models. Each broken model must be refused with the right cause, the good one passed,
 * and the test must not touch anything outside the window.
 *
 *   good        32 MB part in the 32 MB window
 *   mirror16    16 MB part in the 32 MB window (address bit 24 ignored): what a wrong part guess looks like
 *   addr_low N  address bit N stuck low (writes land on the twin with that bit clear)
 *   addr_high N address bit N stuck high
 *   addr_short N address bits N and N+1 bridged (wired-OR): only the second address pass sees it
 *   data_low N  data bit N reads 0
 *   short N     data bits N and N+1 shorted (wired-AND)
 *   absent      no part: the bus reads back a constant
 *   floating    no part: the bus reads back the last value written (bus capacitance)
 *   decay       one cell at 31 MB loses its value between write and read (pattern test catches it)
 *   cell_high   one cell at 31 MB has bit 16 stuck high: the pattern there has that bit set, so only
 *               the inverse pass sees it
 *
 * Known equivalent mutants (no model here tells them apart): dropping the walking-0 half of the data
 * test, and stopping the second address pass below 16 MB (the 8 MB step already sees a 23/24 bridge). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN (32u << 20)

enum { M_GOOD, M_MIRROR16, M_ADDR_LOW, M_ADDR_HIGH, M_ADDR_SHORT, M_DATA_LOW, M_SHORT, M_ABSENT, M_FLOATING, M_DECAY, M_CELL_HIGH };
static int g_model, g_arg;
static uint32_t *g_mem;           /* WIN bytes */
static uint32_t g_bus;            /* last value on the bus (floating model) */
static unsigned long g_accesses;
static uint32_t g_bad_off;        /* first access outside the window, or 0 */
static int g_bad;

static uint32_t phys(uint32_t off) {
    if (off >= WIN || (off & 3u)) { if (!g_bad) { g_bad = 1; g_bad_off = off; } return 0; }
    switch (g_model) {
    case M_MIRROR16: return off & ((16u << 20) - 1u);
    case M_ADDR_LOW: return off & ~(1u << g_arg);
    case M_ADDR_HIGH: return (off | (1u << g_arg)) & (WIN - 1u);
    case M_ADDR_SHORT: return (off & (3u << g_arg)) ? ((off | (3u << g_arg)) & (WIN - 1u)) : off;
    default: return off;
    }
}

static uint32_t rd(uint32_t off) {
    g_accesses++;
    uint32_t v = g_mem[phys(off) / 4u];
    switch (g_model) {
    case M_DATA_LOW: v &= ~(1u << g_arg); break;
    case M_SHORT: {
        uint32_t a = (v >> g_arg) & 1u, b = (v >> (g_arg + 1)) & 1u, w = a & b;
        v = (v & ~(3u << g_arg)) | (w << g_arg) | (w << (g_arg + 1));
        break;
    }
    case M_ABSENT: v = 0xFFFFFFFFu; break;
    case M_FLOATING: v = g_bus; break;
    case M_DECAY: if (off == 0x01F00000u) v ^= 0x00010000u; break;
    case M_CELL_HIGH: if (off == 0x01F00000u) v |= 0x00010000u; break;
    default: break;
    }
    return v;
}

static void wr(uint32_t off, uint32_t v) {
    g_accesses++;
    g_bus = v;
    g_mem[phys(off) / 4u] = v;
}

#define SDRT_RD(off)      rd(off)
#define SDRT_WR(off, val) wr((off), (val))
#define SDRT_SYNC()       ((void)0)
#include "pedal_sdram_test.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static sdrt_result_t run(int model, int arg) {
    g_model = model;
    g_arg = arg;
    g_bus = 0;
    g_bad = 0;
    g_accesses = 0;
    /* Power-up garbage, so a model cannot pass on zeros. */
    uint32_t x = 0x12345678u;
    for (uint32_t i = 0; i < WIN / 4u; i += 1021u) { x = x * 1664525u + 1013904223u; g_mem[i] = x; }
    sdrt_result_t r = sdrt_run(WIN);
    CHECK(!g_bad, "model %d/%d touched offset 0x%X outside the window", model, arg, g_bad_off);
    return r;
}

static const char *code_name(uint32_t c) {
    static const char *n[] = { "OK", "DATA", "ADDR", "PATTERN" };
    return c < 4u ? n[c] : "?";
}

int main(void) {
    g_mem = calloc(WIN / 4u, sizeof(uint32_t));
    if (!g_mem) return 2;

    sdrt_result_t r = run(M_GOOD, 0);
    CHECK(r.code == SDRT_OK, "good part refused: %s 0x%X", code_name(r.code), r.detail);
    printf("good 32 MB part: %s, %lu word accesses\n", code_name(r.code), g_accesses);
    CHECK(g_accesses < 20000u, "self-test too long for boot: %lu accesses", g_accesses);

    r = run(M_MIRROR16, 0);
    CHECK(r.code == SDRT_ADDR && r.detail == (16u << 20), "16 MB part: %s 0x%X", code_name(r.code), r.detail);
    printf("16 MB part in a 32 MB window: %s at 0x%X (= real size)\n", code_name(r.code), r.detail);

    for (int bit = 2; bit < 25; bit++) {
        r = run(M_ADDR_LOW, bit);
        CHECK(r.code == SDRT_ADDR && r.detail == (1u << bit), "addr bit %d low: %s 0x%X", bit, code_name(r.code), r.detail);
        r = run(M_ADDR_HIGH, bit);
        CHECK(r.code == SDRT_ADDR && r.detail <= (1u << bit), "addr bit %d high: %s", bit, code_name(r.code));
    }
    for (int bit = 2; bit < 24; bit++) {
        r = run(M_ADDR_SHORT, bit);
        CHECK(r.code == SDRT_ADDR, "addr bits %d/%d bridged: %s", bit, bit + 1, code_name(r.code));
    }
    printf("address bits 2..24 stuck low / high, neighbours bridged: all refused\n");

    for (int bit = 0; bit < 32; bit++) {
        r = run(M_DATA_LOW, bit);
        CHECK(r.code == SDRT_DATA && r.detail == (1u << bit), "data bit %d low: %s 0x%X", bit, code_name(r.code), r.detail);
    }
    for (int bit = 0; bit < 31; bit++) {
        r = run(M_SHORT, bit);
        CHECK(r.code == SDRT_DATA && (r.detail & ~(3u << bit)) == 0u && r.detail != 0u,
              "data bits %d/%d shorted: %s 0x%X", bit, bit + 1, code_name(r.code), r.detail);
    }
    printf("data bits stuck low / shorted pairs: all refused\n");

    r = run(M_ABSENT, 0);
    CHECK(r.code == SDRT_DATA, "absent part: %s", code_name(r.code));
    r = run(M_FLOATING, 0);
    CHECK(r.code != SDRT_OK, "floating bus passed");
    printf("no part (constant bus: %s, floating bus: %s): refused\n", code_name(SDRT_DATA), code_name(r.code));

    r = run(M_DECAY, 0);
    CHECK(r.code == SDRT_PATTERN && r.detail == 0x01F00000u, "decaying cell: %s 0x%X", code_name(r.code), r.detail);
    printf("one bad cell at 31 MB: %s at 0x%X\n", code_name(r.code), r.detail);
    r = run(M_CELL_HIGH, 0);
    CHECK(r.code == SDRT_PATTERN && r.detail == 0x01F00000u, "stuck-high cell: %s 0x%X", code_name(r.code), r.detail);
    printf("one cell with a bit stuck high at 31 MB: %s at 0x%X\n", code_name(r.code), r.detail);

    free(g_mem);
    printf(fails ? "test_sdram: %d FAILED\n" : "test_sdram: ok\n", fails);
    return fails ? 1 : 0;
}
