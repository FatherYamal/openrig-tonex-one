/* Host test: where the TONEX Pedal takes its cold blob from (pedal_cold_src.h, run by board_pedal.c's
 * sdram_init): RAM boot wins whenever the host set the preload flag, flash only after boot_stub's
 * "FLSH", and the flash is never read without it (in SDP mode the FlexSPI is not set up). */
#include <stdint.h>
#include <stdio.h>
#include "cold.h"

static uint32_t g_flash_word0;
static int g_flash_reads;
#define PEDAL_COLD_FLASH_WORD0() (g_flash_reads++, g_flash_word0)
#include "pedal_cold_src.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t pick(uint32_t preload, uint32_t flsh, uint32_t word0, uint32_t *why, int *reads) {
    g_flash_word0 = word0;
    g_flash_reads = 0;
    *why = 0u;
    uint32_t r = pedal_cold_source(preload, flsh, why);
    *reads = g_flash_reads;
    return r;
}

int main(void) {
    uint32_t why;
    int reads;
    const uint32_t junk = 0xDEADBEEFu;
    CHECK(pick(COLD_MAGIC, 0u, junk, &why, &reads) == COLD_SRC_STAGING && reads == 0, "RAM boot");
    CHECK(pick(COLD_MAGIC, COLD_FLASH_BOOT_MAGIC, COLD_MAGIC, &why, &reads) == COLD_SRC_STAGING && reads == 0,
          "preload flag wins over a stale FLSH (as on the One)");
    CHECK(pick(0u, COLD_FLASH_BOOT_MAGIC, COLD_MAGIC, &why, &reads) == COLD_SRC_FLASH && reads == 1, "flash boot");
    CHECK(pick(0u, COLD_FLASH_BOOT_MAGIC, 0xFFFFFFFFu, &why, &reads) == 0u && why == 6u, "flash boot, erased slot");
    CHECK(pick(junk, junk, COLD_MAGIC, &why, &reads) == 0u && why == 1u && reads == 0,
          "neither flag: fault 1, flash never read");
    CHECK(pick(0u, 0u, COLD_MAGIC, &why, &reads) == 0u && why == 1u && reads == 0, "zeroed OCRAM");
    CHECK(pedal_cold_source_max(COLD_SRC_STAGING) == COLD_STAGING_MAX, "staging limit");
    CHECK(pedal_cold_source_max(COLD_SRC_FLASH) == 0x10000u, "flash slot 64 KB (0x28000..0x37FFF)");
    CHECK(COLD_FLASH_AHB_ADDR == 0x60028000u && COLD_FLASH_BOOT_FLAG == 0x2027FFE0u, "addresses as boot_stub / flash_ops.rs");
    printf(fails ? "test_cold_src: %d FAILED\n" : "test_cold_src: ok\n", fails);
    return fails ? 1 : 0;
}
