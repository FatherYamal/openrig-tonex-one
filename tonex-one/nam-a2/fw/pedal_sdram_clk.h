/* TONEX Pedal: is the SEMC clock already the one sdram_pedal.c would set?
 *
 * PLL2 (SYS PLL) powered, enabled, not bypassed, locked, 528 MHz (DIV_SELECT 1); PLL2 PFD2 fraction 29 and
 * not gated (~328 MHz); SEMC from the alternate clock (SEMC_CLK_SEL 1) = PLL2 PFD2 (SEMC_ALT_CLK_SEL 0),
 * SEMC_PODF 1 (~164 MHz); the SEMC clock gate (CCGR3 CG2) on.
 *
 * A flash boot goes through IK's boot DCD first (dual boot: the ROM runs IK's IVT, whose DCD at flash 0x1030
 * sets exactly this and brings the SDRAM up; the loader keeps PFD2). The SEMC is then running the SDRAM, and
 * sdram_pedal.c leaves that clock alone instead of gating PFD2 under it. An SDP (RAM) boot gets the reset
 * clocks (CBCDR SEMC_CLK_SEL 0, SEMC_PODF 2) and takes the full path, as tested on 2026-12-08.
 * Header-only so tests/host/test_sdram_clk.c checks the same code. */
#ifndef PEDAL_SDRAM_CLK_H
#define PEDAL_SDRAM_CLK_H
#include <stdint.h>

#define PSC_PLL_SYS_LOCK       (1u << 31)
#define PSC_PLL_SYS_BYPASS     (1u << 16)
#define PSC_PLL_SYS_ENABLE     (1u << 13)
#define PSC_PLL_SYS_POWERDOWN  (1u << 12)
#define PSC_PLL_SYS_DIV_SELECT (1u << 0)
#define PSC_PFD2_SHIFT         16
#define PSC_PFD2_GATE          (1u << 23)
#define PSC_PFD2_FRAC          (0x3Fu << PSC_PFD2_SHIFT)
#define PSC_SEMC_CLK_SEL       (1u << 6)
#define PSC_SEMC_ALT_CLK_SEL   (1u << 7)
#define PSC_SEMC_PODF_MASK     (7u << 16)
#define PSC_CCGR3_SEMC_MASK    (3u << 4)

static inline int pedal_semc_clock_ready(uint32_t pll_sys, uint32_t pfd528, uint32_t cbcdr, uint32_t ccgr3) {
    const uint32_t pll_mask = PSC_PLL_SYS_LOCK | PSC_PLL_SYS_BYPASS | PSC_PLL_SYS_ENABLE | PSC_PLL_SYS_POWERDOWN
                              | PSC_PLL_SYS_DIV_SELECT;
    if ((pll_sys & pll_mask) != (PSC_PLL_SYS_LOCK | PSC_PLL_SYS_ENABLE | PSC_PLL_SYS_DIV_SELECT)) return 0;
    if ((pfd528 & (PSC_PFD2_GATE | PSC_PFD2_FRAC)) != (29u << PSC_PFD2_SHIFT)) return 0;
    if ((cbcdr & (PSC_SEMC_CLK_SEL | PSC_SEMC_ALT_CLK_SEL | PSC_SEMC_PODF_MASK)) != (PSC_SEMC_CLK_SEL | (1u << 16)))
        return 0;
    return (ccgr3 & PSC_CCGR3_SEMC_MASK) == PSC_CCGR3_SEMC_MASK;
}

#endif
