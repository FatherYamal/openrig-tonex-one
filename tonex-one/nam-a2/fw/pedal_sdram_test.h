#ifndef TONEX_PEDAL_SDRAM_TEST_H
#define TONEX_PEDAL_SDRAM_TEST_H
/* TONEX Pedal: SDRAM self-test run once at boot by sdram_pedal.c, before any SDRAM is handed out.
 * Kept free of hardware access so tests/host/test_sdram.c can run the same code against memory
 * models (good part, a 16 MB part in the 32 MB window, stuck address / data lines, no part).
 *
 * The includer defines word access by byte offset from the SDRAM base:
 *   SDRT_RD(off)       -> uint32_t
 *   SDRT_WR(off, val)
 *   SDRT_SYNC()        (memory barrier between write and read-back passes; may be empty)
 *
 * Order: data bus (walking 1 and 0 on one word), address bus (every power-of-two offset up to the
 * window size, so a part that mirrors at 16 MB fails here), then pattern / inverse at spread offsets.
 * Returns the first failure, so the boot record names one cause. */
#include <stdint.h>

enum {
    SDRT_OK = 0,
    SDRT_DATA = 1,      /* detail: mask of the data bits that read back wrong */
    SDRT_ADDR = 2,      /* detail: power-of-two offset that aliases offset 0 or another tested offset
                         * (that address line stuck or shorted, or no part). A part that mirrors gives
                         * detail = its real size (16 MB part: 0x1000000). */
    SDRT_PATTERN = 3,   /* detail: offset that failed pattern / inverse */
};

typedef struct {
    uint32_t code;
    uint32_t detail;
} sdrt_result_t;

#define SDRT_PAT  0xAAAAAAAAu
#define SDRT_ANTI 0x55555555u

static sdrt_result_t sdrt_fail(uint32_t code, uint32_t detail) {
    sdrt_result_t r = { code, detail };
    return r;
}

/* Walking 1 and walking 0 at offset `off`. */
static sdrt_result_t sdrt_data_bus(uint32_t off) {
    for (uint32_t bit = 0; bit < 32u; bit++) {
        uint32_t v = 1u << bit;
        SDRT_WR(off, v);
        SDRT_SYNC();
        uint32_t got = SDRT_RD(off);
        if (got != v) return sdrt_fail(SDRT_DATA, got ^ v);
        SDRT_WR(off, ~v);
        SDRT_SYNC();
        got = SDRT_RD(off);
        if (got != ~v) return sdrt_fail(SDRT_DATA, got ^ ~v);
    }
    return sdrt_fail(SDRT_OK, 0u);
}

/* Offsets 4, 8, 16, ... < size (word address lines), checked against offset 0 and each other. */
static sdrt_result_t sdrt_address_bus(uint32_t size) {
    SDRT_WR(0u, SDRT_PAT);
    for (uint32_t o = 4u; o != 0u && o < size; o <<= 1) SDRT_WR(o, SDRT_PAT);
    SDRT_WR(0u, SDRT_ANTI);
    SDRT_SYNC();
    for (uint32_t o = 4u; o != 0u && o < size; o <<= 1) {
        if (SDRT_RD(o) != SDRT_PAT) return sdrt_fail(SDRT_ADDR, o);
    }
    SDRT_WR(0u, SDRT_PAT);
    for (uint32_t t = 4u; t != 0u && t < size; t <<= 1) {
        SDRT_WR(t, SDRT_ANTI);
        SDRT_SYNC();
        if (SDRT_RD(0u) != SDRT_PAT) return sdrt_fail(SDRT_ADDR, t);
        for (uint32_t o = 4u; o != 0u && o < size; o <<= 1) {
            if (o != t && SDRT_RD(o) != SDRT_PAT) return sdrt_fail(SDRT_ADDR, t);
        }
        SDRT_WR(t, SDRT_PAT);
    }
    return sdrt_fail(SDRT_OK, 0u);
}

/* Pattern then inverse at 1, 2, 4, 8, 16 and 31 MB (those inside `size`) and the last word. */
static sdrt_result_t sdrt_patterns(uint32_t size) {
    static const uint32_t offs[] = { 0x00100000u, 0x00200000u, 0x00400000u, 0x00800000u,
                                     0x01000000u, 0x01F00000u, 0xFFFFFFFFu };
    const uint32_t n = (uint32_t)(sizeof(offs) / sizeof(offs[0]));
#define SDRT_OFF(i) (offs[i] == 0xFFFFFFFFu ? size - 4u : offs[i])
#define SDRT_VAL(o) (0xA5A50000u ^ ((o) * 2654435761u))
    for (uint32_t i = 0; i < n; i++) {
        uint32_t o = SDRT_OFF(i);
        if (o < size) SDRT_WR(o, SDRT_VAL(o));
    }
    SDRT_SYNC();
    for (uint32_t i = 0; i < n; i++) {
        uint32_t o = SDRT_OFF(i);
        if (o >= size) continue;
        if (SDRT_RD(o) != SDRT_VAL(o)) return sdrt_fail(SDRT_PATTERN, o);
        SDRT_WR(o, ~SDRT_VAL(o));
    }
    SDRT_SYNC();
    for (uint32_t i = 0; i < n; i++) {
        uint32_t o = SDRT_OFF(i);
        if (o < size && SDRT_RD(o) != ~SDRT_VAL(o)) return sdrt_fail(SDRT_PATTERN, o);
    }
#undef SDRT_OFF
#undef SDRT_VAL
    return sdrt_fail(SDRT_OK, 0u);
}

/* The whole boot self-test over a window of `size` bytes (a power of two). */
static sdrt_result_t sdrt_run(uint32_t size) {
    sdrt_result_t r = sdrt_data_bus(0u);
    if (r.code == SDRT_OK) r = sdrt_data_bus(size - 4u);
    if (r.code == SDRT_OK) r = sdrt_address_bus(size);
    if (r.code == SDRT_OK) r = sdrt_patterns(size);
    return r;
}

#endif /* TONEX_PEDAL_SDRAM_TEST_H */
