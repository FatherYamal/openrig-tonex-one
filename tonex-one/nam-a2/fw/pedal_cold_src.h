#ifndef TONEX_PEDAL_COLD_SRC_H
#define TONEX_PEDAL_COLD_SRC_H
/* TONEX Pedal: where board_pedal.c's sdram_init() takes the cold blob from. Kept free of hardware
 * access so tests/host/test_cold_src.c can run the same decision on the host.
 *
 *   RAM boot (build_pedal.py over SDP): the host parked the blob at COLD_STAGING_ADDR and set the
 *     preload flag last. This wins whenever the flag is set, as on the One (sdram.c).
 *   Flash boot (not used yet; the planned install in TONEX-PEDAL-SELVITYS.md): boot_stub.c stamped
 *     "FLSH" at COLD_FLASH_BOOT_FLAG, and the blob sits at flash 0x28000 (AHB 0x60028000, 64 KB slot).
 *     The flash is read only after "FLSH" is seen: in SDP mode the FlexSPI is not set up.
 *
 * The includer defines PEDAL_COLD_FLASH_WORD0() (reads the first word of the flash slot).
 * Returns COLD_SRC_STAGING or COLD_SRC_FLASH, or 0 with *why set to the fault record's check number:
 *   1 neither a preload flag nor a flash boot; 6 flash boot but no COLD magic in the flash slot. */
#include <stdint.h>

#define COLD_SRC_STAGING   1u
#define COLD_SRC_FLASH     2u
#define COLD_FLASH_SLOT    0x10000u      /* 0x28000..0x37FFF, the One's layout */

static uint32_t pedal_cold_source(uint32_t preload_flag, uint32_t flash_boot_flag, uint32_t *why) {
    if (preload_flag == COLD_MAGIC) return COLD_SRC_STAGING;
    if (flash_boot_flag != COLD_FLASH_BOOT_MAGIC) { *why = 1u; return 0u; }
    if (PEDAL_COLD_FLASH_WORD0() != COLD_MAGIC) { *why = 6u; return 0u; }
    return COLD_SRC_FLASH;
}

/* Largest blob (bytes) the source can hold. */
static uint32_t pedal_cold_source_max(uint32_t src) {
    return src == COLD_SRC_FLASH ? COLD_FLASH_SLOT : COLD_STAGING_MAX;
}

#endif /* TONEX_PEDAL_COLD_SRC_H */
