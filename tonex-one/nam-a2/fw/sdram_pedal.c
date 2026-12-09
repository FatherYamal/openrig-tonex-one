/* TONEX Pedal: SEMC SDRAM (W9825G6KH-6I, 32 MB, 16-bit) bring-up. Built only with
 * `build_pedal.py` (OPENRIG_PEDAL_SDRAM, the default; `--no-sdram` drops it and board_pedal.c reports SDRAM down).
 *
 * Register values are the One's (sdram.c). The Pedal's own boot DCD programs the same EMC pads, the
 * same SEMC clock (PLL2 PFD2 frac 29, SEMC_PODF 1, ~164 MHz) and the same SEMC registers; the one
 * difference is BR0 = 0x8000001B, a 32 MB window (checked 2026-12-08, TONEX-PEDAL-SELVITYS.md).
 *
 * Differences from sdram.c, all for "a failure must leave the Pedal playing":
 *   - every wait has a timeout, and IPCMDERR is checked;
 *   - the self-test (pedal_sdram_test.h) covers the data bus, every address line up to 32 MB (a part
 *     that mirrors at 16 MB fails) and spread patterns, before anything is handed out;
 *   - on any failure the EMC pads go back to GPIO inputs, SEMC is disabled and sdram_ok() stays 0;
 *   - the cold-code window stays in ITCM (board_pedal.c): SDRAM holds data only, so audio and the
 *     editor never depend on it.
 * Flash boot (dual boot): the ROM has run IK's boot DCD, so the SEMC clock is already set and the SDRAM is
 * already running. The clock is then left as it is (pedal_sdram_clk.h: no PFD2 re-gating under a live SEMC);
 * the SEMC registers, the IP init (precharge all, refresh, mode set: valid on a running part) and the
 * self-test run as on an SDP boot. What was found is recorded (record word 7, PRE_* bits).
 * The outcome is recorded at PEDAL_SDRAM_REC_ADDR in OCRAM for `build_pedal.py --status`.
 * Called from board_pedal.c's sdram_init() after the cold copy, before dsp_init(). No interrupts are
 * enabled yet, and D-cache is off (board policy), so no cache maintenance is needed. */
#include "sdram.h"
#include "board.h"
#include "../deps/imxrt.h"
#include "pedal_sdram_clk.h"

#define SDRAM_BR0_32MB        0x8000001Bu   /* base | MS=13 (32 MB) | VLD */
#define SEMC_IPCMD_KEY        0xA55A0000u
#define SEMC_IP_PRECHARGE_ALL (SEMC_IPCMD_KEY | 0x0Fu)
#define SEMC_IP_AUTOREFRESH   (SEMC_IPCMD_KEY | 0x0Cu)
#define SEMC_IP_MODESET       (SEMC_IPCMD_KEY | 0x0Au)

#define PFD2_FRAC_SHIFT  16
#define PFD2_CLKGATE     (1u << 23)
#define PFD2_FRAC_MASK   (0x3Fu << PFD2_FRAC_SHIFT)

#define EMC_PADS   41u            /* EMC_00..EMC_40 as the Pedal's DCD; EMC_41 is the blue B light */
#define TIMEOUT_1MS 600000u       /* core cycles at 600 MHz */

/* Boot record: magic, result (1 up / 0 down), stage reached or failed, detail, window size,
 * self-test microseconds, SEMC_INTR at the end, what was there at entry (PRE_*). */
#define PEDAL_SDRAM_REC_ADDR  0x2027C880u
#define PEDAL_SDRAM_REC_MAGIC 0x52445350u   /* "PSDR" */
enum {
    ST_OK = 0, ST_PLL = 1, ST_PODF = 2, ST_IDLE = 3, ST_PRECHARGE = 4, ST_REFRESH = 5, ST_MODESET = 6,
    ST_TEST_DATA = 7, ST_TEST_ADDR = 8, ST_TEST_PATTERN = 9,
};

/* Record word 7: the state found at entry. */
#define PRE_CLOCK_READY  (1u << 0)   /* SEMC clock already as sdram_clock() sets it: left alone */
#define PRE_SEMC_ON      (1u << 1)   /* SEMC enabled with a valid BR0 (a boot DCD brought the SDRAM up) */
#define PRE_RECORD       (1u << 31)  /* word 7 is this field (older builds wrote 0) */

static int g_ok;
static uint32_t g_pre;
static uint8_t *g_bump;
static uint8_t *g_bump_end;

#define SDRT_RD(off)      (*(volatile uint32_t *)(SDRAM_BASE + (off)))
#define SDRT_WR(off, val) (*(volatile uint32_t *)(SDRAM_BASE + (off)) = (val))
#define SDRT_SYNC()       __asm__ volatile("dsb" ::: "memory")
#include "pedal_sdram_test.h"

static void record(uint32_t ok, uint32_t stage, uint32_t detail, uint32_t us) {
    volatile uint32_t *r = (volatile uint32_t *)PEDAL_SDRAM_REC_ADDR;
    r[1] = ok;
    r[2] = stage;
    r[3] = detail;
    r[4] = SDRAM_SIZE;
    r[5] = us;
    r[6] = SEMC_INTR;
    r[7] = g_pre;
    r[0] = PEDAL_SDRAM_REC_MAGIC;
}

/* Wait until (*reg & mask) == want, at most `cycles` core cycles. */
static int wait_bits(volatile uint32_t *reg, uint32_t mask, uint32_t want, uint32_t cycles) {
    uint32_t t0 = board_cycles();
    while ((*reg & mask) != want) {
        if ((board_cycles() - t0) > cycles) return 0;
    }
    return 1;
}

static void sdram_pins(uint32_t mux0) {
    volatile uint32_t *mux = &IOMUXC_SW_MUX_CTL_PAD_GPIO_EMC_00;
    volatile uint32_t *pad = &IOMUXC_SW_PAD_CTL_PAD_GPIO_EMC_00;
    for (uint32_t i = 0; i < EMC_PADS; i++) {
        if (mux0 == 0u) {
            mux[i] = (i == 39u) ? 0x10u : 0x0u;   /* ALT0 SEMC; DQS (EMC_39) with SION, as the DCD */
            pad[i] = 0x000110F9u;
        } else {
            mux[i] = mux0;                         /* back to GPIO (ALT5); GDIR is still input */
        }
    }
}

static uint32_t sdram_clock(void) {
    if (g_pre & PRE_CLOCK_READY) return ST_OK;
    if ((CCM_ANALOG_PLL_SYS & CCM_ANALOG_PLL_SYS_POWERDOWN) || !(CCM_ANALOG_PLL_SYS & CCM_ANALOG_PLL_SYS_ENABLE)) {
        CCM_ANALOG_PLL_SYS = CCM_ANALOG_PLL_SYS_ENABLE | CCM_ANALOG_PLL_SYS_DIV_SELECT;
        if (!wait_bits(&CCM_ANALOG_PLL_SYS, CCM_ANALOG_PLL_SYS_LOCK, CCM_ANALOG_PLL_SYS_LOCK, 10u * TIMEOUT_1MS))
            return ST_PLL;
    }
    uint32_t pfd = CCM_ANALOG_PFD_528 | PFD2_CLKGATE;
    CCM_ANALOG_PFD_528 = pfd;
    pfd = (CCM_ANALOG_PFD_528 & ~PFD2_FRAC_MASK) | (29u << PFD2_FRAC_SHIFT);   /* ~328 MHz */
    pfd &= ~PFD2_CLKGATE;
    CCM_ANALOG_PFD_528 = pfd;
    if (!wait_bits(&CCM_CDHIPR, CCM_CDHIPR_SEMC_PODF_BUSY, 0u, TIMEOUT_1MS)) return ST_PODF;
    uint32_t cbcdr = CCM_CBCDR;
    cbcdr &= ~(CCM_CBCDR_SEMC_PODF(7) | CCM_CBCDR_SEMC_ALT_CLK_SEL);
    cbcdr |= CCM_CBCDR_SEMC_CLK_SEL | CCM_CBCDR_SEMC_PODF(1);                  /* ~164 MHz */
    CCM_CBCDR = cbcdr;
    if (!wait_bits(&CCM_CDHIPR, CCM_CDHIPR_SEMC_PODF_BUSY, 0u, TIMEOUT_1MS)) return ST_PODF;
    CCM_CCGR3 |= CCM_CCGR3_SEMC(CCM_CCGR_ON);
    return ST_OK;
}

static void sdram_semc_program(void) {
    SEMC_MCR      = 0x10000004u;
    SEMC_BMCR0    = 0x00030524u;
    SEMC_BMCR1    = 0x06030524u;
    SEMC_BR0      = SDRAM_BR0_32MB;
    SEMC_BR1 = 0; SEMC_BR2 = 0; SEMC_BR3 = 0;
    SEMC_BR4 = 0; SEMC_BR5 = 0; SEMC_BR6 = 0; SEMC_BR7 = 0; SEMC_BR8 = 0;
    SEMC_IOCR     = 0x000079A8u;
    SEMC_SDRAMCR0 = 0x00000F31u;   /* 16-bit, burst 8, 9 column bits, CL 3 */
    SEMC_SDRAMCR1 = 0x00652922u;
    SEMC_SDRAMCR2 = 0x00010920u;
    SEMC_SDRAMCR3 = 0x50210A08u;   /* refresh off until the IP init is done */
    SEMC_DBICR0   = 0x00000021u;
    SEMC_DBICR1   = 0x00888888u;
    SEMC_IPCR1    = 0x00000002u;
    SEMC_IPCR2    = 0x00000000u;
}

/* One IP command; 0 on timeout or IPCMDERR. */
static int ipcmd(uint32_t cmd) {
    if (!wait_bits(&SEMC_STS0, SEMC_STS0_IDLE, SEMC_STS0_IDLE, TIMEOUT_1MS)) return 0;
    SEMC_INTR = SEMC_INTR_IPCMDDONE | SEMC_INTR_IPCMDERR;   /* W1C */
    SEMC_IPCR0 = SDRAM_BASE;
    SEMC_IPCMD = cmd;
    uint32_t t0 = board_cycles();
    for (;;) {
        uint32_t intr = SEMC_INTR;
        if (intr & SEMC_INTR_IPCMDERR) { SEMC_INTR = SEMC_INTR_IPCMDERR; return 0; }
        if (intr & SEMC_INTR_IPCMDDONE) { SEMC_INTR = SEMC_INTR_IPCMDDONE; return 1; }
        if ((board_cycles() - t0) > TIMEOUT_1MS) return 0;
    }
}

static uint32_t sdram_ip_init(void) {
    if (!ipcmd(SEMC_IP_PRECHARGE_ALL)) return ST_PRECHARGE;
    if (!ipcmd(SEMC_IP_AUTOREFRESH)) return ST_REFRESH;
    if (!ipcmd(SEMC_IP_AUTOREFRESH)) return ST_REFRESH;
    SEMC_IPTXDAT = 0x00000033u;    /* burst 8, CL 3 */
    if (!ipcmd(SEMC_IP_MODESET)) return ST_MODESET;
    SEMC_SDRAMCR3 = 0x50210A09u;   /* refresh on */
    return ST_OK;
}

static void sdram_down(void) {
    SEMC_BR0 = 0u;
    SEMC_MCR |= SEMC_MCR_MDIS;
    sdram_pins(5u);
}

int pedal_sdram_up(void) {
    g_ok = 0;
    g_bump = 0;
    g_bump_end = 0;
    g_pre = PRE_RECORD;
    if (pedal_semc_clock_ready(CCM_ANALOG_PLL_SYS, CCM_ANALOG_PFD_528, CCM_CBCDR, CCM_CCGR3)) g_pre |= PRE_CLOCK_READY;
    if ((CCM_CCGR3 & CCM_CCGR3_SEMC(CCM_CCGR_ON)) == CCM_CCGR3_SEMC(CCM_CCGR_ON)   /* never read a gated SEMC */
        && !(SEMC_MCR & SEMC_MCR_MDIS) && (SEMC_BR0 & 1u)) g_pre |= PRE_SEMC_ON;
    uint32_t stage = sdram_clock();
    if (stage != ST_OK) {             /* clock not changed or half-changed: pads still untouched */
        record(0u, stage, 0u, 0u);
        return 0;
    }
    record(0u, 0x81u, 0u, 0u);        /* in progress: pads and IP commands (a hang or fault stops here) */
    sdram_pins(0u);
    board_delay_ms(1);                /* > 200 us of clock before the first command */
    sdram_semc_program();
    stage = sdram_ip_init();
    if (stage != ST_OK) {
        sdram_down();
        record(0u, stage, 0u, 0u);
        return 0;
    }
    record(0u, 0x82u, 0u, 0u);        /* in progress: self-test */
    uint32_t t0 = board_cycles();
    sdrt_result_t r = sdrt_run(SDRAM_SIZE);
    uint32_t us = (board_cycles() - t0) / 600u;
    if (r.code != SDRT_OK) {
        sdram_down();
        record(0u, ST_TEST_DATA - 1u + r.code, r.detail, us);
        return 0;
    }
    /* Same layout as the One: the first 64 KB stay unused (the One's cold window), so sdram_march
     * and the looper's top reserve behave the same. */
    g_bump = (uint8_t *)(SDRAM_BASE + SDRAM_COLD_RESERVE);
    g_bump_end = (uint8_t *)(SDRAM_BASE + SDRAM_SIZE);
    g_ok = 1;
    record(1u, ST_OK, 0u, us);
    return 1;
}

int sdram_ok(void) { return g_ok; }

void *sdram_alloc(size_t bytes) {
    if (!g_ok || bytes == 0) return 0;
    uintptr_t p = ((uintptr_t)g_bump + 31u) & ~(uintptr_t)31u;
    if (p + bytes < p || (uint8_t *)(p + bytes) > g_bump_end) return 0;
    g_bump = (uint8_t *)(p + bytes);
    return (void *)p;
}

size_t sdram_bytes_free(void) {
    if (!g_ok) return 0;
    uintptr_t p = ((uintptr_t)g_bump + 31u) & ~(uintptr_t)31u;
    if ((uint8_t *)p >= g_bump_end) return 0;
    return (size_t)(g_bump_end - (uint8_t *)p);
}

/* As sdram.c: write / check+invert / check over [offset, offset+nbytes), at most 2 MB, never below
 * 64 KB. Callers keep it to the looper's top reserve (main.c SysEx 0x09 default). */
uint32_t sdram_march(uint32_t offset, uint32_t nbytes) {
    if (!g_ok) return 0xFFFFFFFFu;
    offset &= ~3u;
    nbytes &= ~3u;
    if (nbytes == 0u || offset >= SDRAM_SIZE || nbytes > (SDRAM_SIZE - offset)) return 0xFFFFFFFFu;
    if (offset < SDRAM_COLD_RESERVE) return 0xFFFFFFFFu;
    if (nbytes > 0x200000u) nbytes = 0x200000u;
    volatile uint32_t *p = (volatile uint32_t *)(SDRAM_BASE + offset);
    uint32_t n = nbytes / 4u, errs = 0;
    for (uint32_t i = 0; i < n; i++) p[i] = (i * 2654435761u) ^ (0xC3A5A55Au + offset);
    __asm__ volatile("dsb" ::: "memory");
    for (uint32_t i = 0; i < n; i++) {
        uint32_t pat = (i * 2654435761u) ^ (0xC3A5A55Au + offset);
        if (p[i] != pat) errs++;
        p[i] = ~pat;
    }
    __asm__ volatile("dsb" ::: "memory");
    for (uint32_t i = 0; i < n; i++) {
        if (p[i] != ~((i * 2654435761u) ^ (0xC3A5A55Au + offset))) errs++;
    }
    return errs;
}
