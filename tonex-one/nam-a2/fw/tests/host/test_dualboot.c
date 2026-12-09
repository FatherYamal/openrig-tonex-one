/* Host test: the TONEX Pedal dual boot decisions (pedal_dualboot.h, used by qspi_ro.c and main.c): which
 * flash layout OpenRig is in, when presets may be loaded and saved, what the app's flash writer may write,
 * which reads must bypass IK's BEE, and the payload header check (the loader's meta_ok). */
#include <stdint.h>
#include <stdio.h>
#include "pedal_dualboot.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

#define MB16 0x01000000u

static void meta_good(uint32_t m[PEDAL_DUAL_META_WORDS]) {
    /* As make_dualboot_image.py writes it (fw 121 792 B, namb 7980 B, cold 46 104 B on 2026-12-09). */
    const uint32_t v[PEDAL_DUAL_META_WORDS] = { 0x524F4244u, 0x60E11000u, 0x20220040u, 121792u, 0x60E34000u,
                                               0x2027D000u, 7980u, 0x20220041u, 0x60E38000u, 46104u, 0x12345678u };
    for (unsigned i = 0; i < PEDAL_DUAL_META_WORDS; i++) m[i] = v[i];
}

int main(void) {
    /* Layout */
    CHECK(pedal_flash_layout(PEDAL_IK_ENTRY, 0x12345678u) == PEDAL_LAYOUT_NONE, "stock IK");
    CHECK(pedal_flash_layout(0xFFFFFFFFu, 0xFFFFFFFFu) == PEDAL_LAYOUT_NONE, "erased");
    CHECK(pedal_flash_layout(PEDAL_IK_ENTRY, PEDAL_ORBG_MAGIC) == PEDAL_LAYOUT_SINGLE, "single-boot install");
    CHECK(pedal_flash_layout(PEDAL_DUAL_LOADER_ENTRY, 0x20001234u) == PEDAL_LAYOUT_DUAL, "dual boot");
    CHECK(pedal_flash_layout(PEDAL_DUAL_LOADER_ENTRY, PEDAL_ORBG_MAGIC) == PEDAL_LAYOUT_DUAL,
          "loader entry wins over a stray ORBG");

    /* Installed (presets load / save) */
    CHECK(pedal_openrig_installed(PEDAL_LAYOUT_SINGLE, 0xFFFFFFFFu), "single");
    CHECK(pedal_openrig_installed(PEDAL_LAYOUT_DUAL, PEDAL_DUAL_META_MAGIC), "dual with payload");
    CHECK(!pedal_openrig_installed(PEDAL_LAYOUT_DUAL, 0xFFFFFFFFu), "dual loader without payload (probe image)");
    CHECK(!pedal_openrig_installed(PEDAL_LAYOUT_NONE, PEDAL_DUAL_META_MAGIC), "payload but IK's own entry");

    /* Flash writer range */
    CHECK(pedal_write_allowed(PEDAL_LAYOUT_DUAL, 0xE10000u, 0x40000u, MB16), "dual: payload as the app writes it");
    CHECK(pedal_write_allowed(PEDAL_LAYOUT_DUAL, 0xE10000u, 0xF0000u, MB16), "dual: whole payload area");
    CHECK(!pedal_write_allowed(PEDAL_LAYOUT_DUAL, 0xE10000u, 0xF1000u, MB16), "dual: into the presets");
    CHECK(!pedal_write_allowed(PEDAL_LAYOUT_DUAL, 0xE0F000u, 0x2000u, MB16), "dual: the loader's block");
    CHECK(!pedal_write_allowed(PEDAL_LAYOUT_DUAL, 0xE00000u, 0x1000u, MB16), "dual: the loader");
    CHECK(!pedal_write_allowed(PEDAL_LAYOUT_DUAL, 0u, 0x38000u, MB16), "dual: single-boot install over IK");
    CHECK(!pedal_write_allowed(PEDAL_LAYOUT_DUAL, 0x1000u, 0x1000u, MB16), "dual: IK's IVT");
    CHECK(!pedal_write_allowed(PEDAL_LAYOUT_DUAL, 0xF00000u, 0x1000u, MB16), "dual: presets (firmware's own path only)");
    CHECK(!pedal_write_allowed(PEDAL_LAYOUT_DUAL, 0u, MB16 - 0x1000u, MB16), "dual: partial restore");
    CHECK(pedal_write_allowed(PEDAL_LAYOUT_DUAL, 0u, MB16, MB16), "dual: Step 2 full restore");
    CHECK(!pedal_write_allowed(PEDAL_LAYOUT_DUAL, 0xE10000u, 0xFFFFF000u, MB16), "dual: wrapping length");
    CHECK(!pedal_write_allowed(PEDAL_LAYOUT_DUAL, 0xE10000u, 0u, MB16), "dual: empty");
    CHECK(pedal_write_allowed(PEDAL_LAYOUT_SINGLE, 0u, 0x38000u, MB16), "single: install as before");
    CHECK(pedal_write_allowed(PEDAL_LAYOUT_NONE, 0u, 0x38000u, MB16), "IK only: first install as before");
    CHECK(pedal_write_allowed(PEDAL_LAYOUT_NONE, 0u, MB16, MB16), "IK only: restore as before");
    CHECK(!pedal_write_allowed(PEDAL_LAYOUT_SINGLE, 0xFFF000u, 0x2000u, MB16), "past the end");
    CHECK(!pedal_write_allowed(PEDAL_LAYOUT_SINGLE, MB16, 0x1000u, MB16), "start past the end");

    /* BEE: IP reads for IK's area only while BEE decrypts */
    CHECK(!pedal_read_needs_ip(0, 0x4000u, 4096u), "no BEE (RAM boot, single boot): AHB");
    CHECK(pedal_read_needs_ip(1, 0x4000u, 4096u), "BEE: inside IK's protected range");
    CHECK(!pedal_read_needs_ip(1, 0x1000u, 8u), "BEE: IVT entry word stays on AHB");
    CHECK(!pedal_read_needs_ip(1, 0x2080u, 4u), "BEE: ORBG word stays on AHB");
    CHECK(!pedal_read_needs_ip(1, 0x1000u, 4096u), "BEE: IVT sector stays on AHB");
    CHECK(!pedal_read_needs_ip(1, 0x2000u, 0x800u), "BEE: up to the region start");
    CHECK(pedal_read_needs_ip(1, 0x2000u, 0x801u), "BEE: one byte into the region");
    CHECK(pedal_read_needs_ip(1, 0x2000u, 4096u), "BEE: sector holding the region start");
    CHECK(pedal_read_needs_ip(1, 0x27FFu, 2u), "BEE: straddling the region start");
    CHECK(pedal_read_needs_ip(1, 0x0u, 0x2801u), "BEE: from 0 into the region");
    CHECK(pedal_read_needs_ip(1, 0x0u, MB16), "BEE: whole-chip SHA");
    CHECK(pedal_read_needs_ip(1, 0xADF000u, 4096u), "BEE: last IK sector");
    CHECK(!pedal_read_needs_ip(1, 0xAE0000u, 4096u), "BEE: past IK's area");
    CHECK(!pedal_read_needs_ip(1, 0xE10000u, 44u), "BEE: payload header");
    CHECK(!pedal_read_needs_ip(1, 0xF00000u, 4096u), "BEE: presets");
    CHECK(PEDAL_BEE_IP_START <= 0x00002800u && 0x00088C00u <= PEDAL_IK_AREA_END, "IK's protected range (test 1) inside the IP area");

    /* Payload header */
    uint32_t m[PEDAL_DUAL_META_WORDS];
    meta_good(m);
    CHECK(pedal_dual_meta_ok(m), "header as written on 2026-12-09");
    meta_good(m); m[0] = 0xFFFFFFFFu;
    CHECK(!pedal_dual_meta_ok(m), "erased");
    meta_good(m); m[3] = 0u;
    CHECK(!pedal_dual_meta_ok(m), "no firmware");
    meta_good(m); m[3] = 121790u;
    CHECK(!pedal_dual_meta_ok(m), "unaligned firmware length");
    meta_good(m); m[9] = 0u;
    CHECK(!pedal_dual_meta_ok(m), "no cold blob");
    meta_good(m); m[1] = 0x60003000u;
    CHECK(!pedal_dual_meta_ok(m), "firmware in IK's area");
    meta_good(m); m[8] = 0x60EFF000u; m[9] = 0x2000u;
    CHECK(!pedal_dual_meta_ok(m), "cold blob past 0xF00000");
    meta_good(m); m[8] = 0x60EFE000u; m[9] = 0x2000u;
    CHECK(pedal_dual_meta_ok(m), "cold blob ending at 0xF00000");
    meta_good(m); m[4] = 0x60F00000u; m[6] = 0u;
    CHECK(pedal_dual_meta_ok(m), "empty namb at the end");
    meta_good(m); m[1] = 0x60E11000u; m[3] = 0xFFFFF000u;
    CHECK(!pedal_dual_meta_ok(m), "wrapping length");

    CHECK(PEDAL_DUAL_META_OFF - PEDAL_DUAL_LOADER_OFF == 0x10000u && PEDAL_DUAL_LOADER_ENTRY == 0x60000000u + PEDAL_DUAL_LOADER_OFF,
          "loader at 0xE00000, payload header one block above");
    printf(fails ? "test_dualboot: %d FAILED\n" : "test_dualboot: ok\n", fails);
    return fails ? 1 : 0;
}
