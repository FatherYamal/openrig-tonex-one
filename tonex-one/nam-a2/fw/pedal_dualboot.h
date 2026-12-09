#ifndef TONEX_PEDAL_DUALBOOT_H
#define TONEX_PEDAL_DUALBOOT_H
/* TONEX Pedal dual boot: how OpenRig finds itself in the flash, and what it may write there. Kept free of
 * hardware access so tests/host/test_dualboot.c runs the same decisions on the host.
 *
 * Two flash layouts carry OpenRig on the Pedal:
 *   single boot  the One's install (flash_ops.rs, Step 3): FCB, IVT, boot_stub, "ORBG" boot_meta at 0x2080,
 *                firmware 0x3000, NAMB 0x25000, cold 0x28000. IK's firmware is gone (Step 2 restores it).
 *   dual boot    IK's firmware stays; only IK's IVT entry word (0x1004) points to the loader at 0xE00000
 *                (TonexPedal probe/fw/dualboot.c). OpenRig is a payload with a "DBOR" header at 0xE10000:
 *                  { 'DBOR', fw_src, fw_dst, fw_len, namb_src, namb_dst, namb_len, entry, cold_src, cold_len,
 *                    sum32 of the words of fw, namb and cold }   (AHB addresses, 11 words)
 *                The loader checks magic and sum and falls back to IK when they are wrong, so an interrupted
 *                payload write leaves a pedal that still starts (IK).
 * The layout is read from the flash, not from how this boot started, so a RAM boot over a dual-boot pedal
 * finds its presets too. The entry word (0x1004), the boot_meta (0x2080) and the payload header lie outside
 * the range IK's BEE decrypts (0x2800..0x88C00), so they read the same over AHB and IP.
 *
 * BEE: in a dual boot the ROM leaves IK's XIP decryption on, and AHB reads of IK's range come back
 * decrypted (switching BEE off makes them bus-fault, test 1b on 2026-12-09). Raw reads of IK's area must use
 * FlexSPI IP commands then: [PEDAL_BEE_IP_START, PEDAL_IK_AREA_END) holds the protected range (from its
 * measured start up to the end of IK's firmware and data, 0xADFFFF, as a margin). Below it (FCB, IVT, the
 * plaintext vector table, "ORBG") AHB reads are raw, so the layout checks keep the AHB path the Pedal has
 * always used; only reads that reach into IK's code take the ROM's IP read. */
#include <stdint.h>

#define PEDAL_IVT_ENTRY_OFF       0x00001004u
#define PEDAL_IK_ENTRY            0x60002000u
#define PEDAL_DUAL_LOADER_ENTRY   0x60E00000u   /* the loader's vector table, XIP at flash 0xE00000 */
#define PEDAL_DUAL_LOADER_OFF     0x00E00000u
#define PEDAL_DUAL_META_OFF       0x00E10000u
#define PEDAL_DUAL_META_MAGIC     0x524F4244u   /* "DBOR" */
#define PEDAL_DUAL_META_WORDS     11u
#define PEDAL_DUAL_PAYLOAD_END    0x00F00000u   /* the loader accepts payload parts up to here */
#define PEDAL_BEE_IP_START        0x00002800u   /* IOMUXC_GPR18 in test 1: BEE region starts at 0x60002800 */
#define PEDAL_IK_AREA_END         0x00AE0000u
#define PEDAL_ORBG_MAGIC          0x4742524Fu   /* "ORBG" (qspi_ro.h QSPI_OPENRIG_MAGIC) */

#define PEDAL_LAYOUT_NONE   0u   /* no OpenRig on the flash (IK only, or empty) */
#define PEDAL_LAYOUT_SINGLE 1u   /* single-boot install ("ORBG" at 0x2080) */
#define PEDAL_LAYOUT_DUAL   2u   /* IK's IVT enters the dual boot loader */

/* ivt_entry: flash word 0x1004; orbg: word 0x2080. The loader entry wins: in a dual boot 0x2080 is IK's. */
static inline uint32_t pedal_flash_layout(uint32_t ivt_entry, uint32_t orbg) {
    if (ivt_entry == PEDAL_DUAL_LOADER_ENTRY) return PEDAL_LAYOUT_DUAL;
    if (orbg == PEDAL_ORBG_MAGIC) return PEDAL_LAYOUT_SINGLE;
    return PEDAL_LAYOUT_NONE;
}

/* Is OpenRig installed (presets may be loaded and saved)? dbor: word at 0xE10000. */
static inline int pedal_openrig_installed(uint32_t layout, uint32_t dbor) {
    if (layout == PEDAL_LAYOUT_SINGLE) return 1;
    return layout == PEDAL_LAYOUT_DUAL && dbor == PEDAL_DUAL_META_MAGIC;
}

/* May the app's flash writer (SysEx 0x45..0x48) write [start, start + total)? In a dual boot only the
 * OpenRig payload (0xE10000..0xEFFFFF: not IK, not the loader, not the presets at 0xF00000), or a whole-chip
 * write from 0 (Step 2 restores a full backup, which also takes the dual boot away). Other layouts: as before. */
static inline int pedal_write_allowed(uint32_t layout, uint32_t start, uint32_t total, uint32_t flash_size) {
    if (total == 0u || start >= flash_size || total > flash_size - start) return 0;
    if (layout != PEDAL_LAYOUT_DUAL) return 1;
    if (start == 0u && total == flash_size) return 1;
    return start >= PEDAL_DUAL_META_OFF && total <= PEDAL_DUAL_PAYLOAD_END - start;
}

/* Must [offset, offset + len) be read with IP commands? Yes when BEE decrypts AHB reads and the range touches
 * IK's encrypted area. */
static inline int pedal_read_needs_ip(int bee_on, uint32_t offset, uint32_t len) {
    return bee_on && len != 0u && offset < PEDAL_IK_AREA_END && (uint64_t)offset + len > PEDAL_BEE_IP_START;
}

/* The payload header as the loader checks it (dualboot.c meta_ok), and the AHB address range given. */
static inline int pedal_dual_meta_ok(const uint32_t m[PEDAL_DUAL_META_WORDS]) {
    const uint32_t lo = 0x60000000u + PEDAL_DUAL_LOADER_OFF, hi = 0x60000000u + PEDAL_DUAL_PAYLOAD_END;
    if (m[0] != PEDAL_DUAL_META_MAGIC) return 0;
    if (m[3] == 0u || (m[3] & 3u) || (m[6] & 3u) || m[9] == 0u || (m[9] & 3u)) return 0;
    if (m[1] < lo || m[1] > hi || m[3] > hi - m[1]) return 0;
    if (m[4] < lo || m[4] > hi || m[6] > hi - m[4]) return 0;
    if (m[8] < lo || m[8] > hi || m[9] > hi - m[8]) return 0;
    return 1;
}

#endif /* TONEX_PEDAL_DUALBOOT_H */
