/* Host test: when sdram_pedal.c leaves the SEMC clock alone (pedal_sdram_clk.h). Yes only for the state IK's
 * boot DCD plus the dual boot loader leave (flash boot, SDRAM already running), or the same state sdram_clock()
 * itself would set; no for the reset clocks of an SDP boot and for every single field that is off. */
#include <stdint.h>
#include <stdio.h>
#include "pedal_sdram_clk.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void) {
    /* IK's DCD: PLL_SYS 0x2001 (+ LOCK once locked), PFD_528 0x001D0000, CBCDR 0x10D40, CCGRx all on.
     * The loader then sets PFD0/1/3 back (0x101D101B) and CBCDR AHB /1, IPG /4 (0x10340). */
    const uint32_t pll = 0x80002001u, pfd = 0x101D101Bu, cbcdr = 0x00010340u, ccgr3 = 0xFFFFFFFFu;
    CHECK(pedal_semc_clock_ready(pll, pfd, cbcdr, ccgr3), "flash boot via IK's DCD and the loader");
    CHECK(pedal_semc_clock_ready(pll, 0x001D0000u, 0x00010D40u, ccgr3), "IK's DCD values as written");
    CHECK(pedal_semc_clock_ready(pll, pfd, cbcdr, 0x00000030u), "only the SEMC gate on in CCGR3");
    CHECK(pedal_semc_clock_ready(pll | 0x00000F00u, pfd ^ 0xFF00FFFFu, cbcdr ^ 0xFFF8FF3Fu, ccgr3 & 0x30u),
          "other fields do not matter");

    /* SDP boot: reset clocks (CBCDR 0x000A8300: SEMC_CLK_SEL 0, SEMC_PODF 2; PFD_528 0x1018101B). */
    CHECK(!pedal_semc_clock_ready(pll, 0x1018101Bu, 0x000A8300u, 0xFFFFFFFFu), "SDP reset clocks");
    CHECK(!pedal_semc_clock_ready(pll, pfd, 0x000A8300u, ccgr3), "CBCDR at reset");

    /* Each field off on its own. */
    CHECK(!pedal_semc_clock_ready(pll & ~(1u << 31), pfd, cbcdr, ccgr3), "PLL2 not locked");
    CHECK(!pedal_semc_clock_ready(pll | (1u << 16), pfd, cbcdr, ccgr3), "PLL2 bypassed");
    CHECK(!pedal_semc_clock_ready(pll & ~(1u << 13), pfd, cbcdr, ccgr3), "PLL2 output disabled");
    CHECK(!pedal_semc_clock_ready(pll | (1u << 12), pfd, cbcdr, ccgr3), "PLL2 powered down");
    CHECK(!pedal_semc_clock_ready(pll & ~1u, pfd, cbcdr, ccgr3), "PLL2 at 480 MHz (DIV_SELECT 0)");
    CHECK(!pedal_semc_clock_ready(pll, pfd | (1u << 23), cbcdr, ccgr3), "PFD2 gated");
    CHECK(!pedal_semc_clock_ready(pll, (pfd & ~(0x3Fu << 16)) | (30u << 16), cbcdr, ccgr3), "PFD2 fraction 30");
    CHECK(!pedal_semc_clock_ready(pll, (pfd & ~(0x3Fu << 16)) | (28u << 16), cbcdr, ccgr3), "PFD2 fraction 28 (> 166 MHz)");
    CHECK(!pedal_semc_clock_ready(pll, (pfd & ~(0x3Fu << 16)) | (61u << 16), cbcdr, ccgr3), "PFD2 fraction 61 (high bit)");
    CHECK(!pedal_semc_clock_ready(pll, pfd, cbcdr & ~(1u << 6), ccgr3), "SEMC from the peripheral clock");
    CHECK(!pedal_semc_clock_ready(pll, pfd, cbcdr | (1u << 7), ccgr3), "SEMC alternate clock = PLL3 PFD1");
    CHECK(!pedal_semc_clock_ready(pll, pfd, (cbcdr & ~(7u << 16)), ccgr3), "SEMC_PODF 0 (~328 MHz)");
    CHECK(!pedal_semc_clock_ready(pll, pfd, (cbcdr & ~(7u << 16)) | (2u << 16), ccgr3), "SEMC_PODF 2");
    CHECK(!pedal_semc_clock_ready(pll, pfd, (cbcdr & ~(7u << 16)) | (5u << 16), ccgr3), "SEMC_PODF 5 (high bit)");
    CHECK(!pedal_semc_clock_ready(pll, pfd, cbcdr, 0xFFFFFFCFu), "SEMC clock gate off");
    CHECK(!pedal_semc_clock_ready(pll, pfd, cbcdr, 0xFFFFFFDFu), "SEMC clock gate run-only (01)");
    CHECK(!pedal_semc_clock_ready(pll, pfd, cbcdr, 0xFFFFFFEFu), "SEMC clock gate 10");

    printf(fails ? "test_sdram_clk: %d FAILED\n" : "test_sdram_clk: ok\n", fails);
    return fails != 0;
}
