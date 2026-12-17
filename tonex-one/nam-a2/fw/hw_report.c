/* Read-only hardware report (hw_report.h). All SDRAM: it runs once per request. */
#include "hw_report.h"
#include "codec.h"
#include "board.h"
#include "cold.h"

#define REG32(a) (*(const volatile uint32_t *)(a))

/* OCOTP shadow registers that hold no secret (hw_report.h). */
#define OCOTP_SHADOW(off) REG32(0x401F4000u + (off))
static const uint16_t k_fuse_extra[] COLD_RODATA = {
    0x620u, 0x630u, 0x640u, 0x660u, 0x670u, 0x680u, 0x6D0u, 0x6E0u, 0x6F0u,
};

COLD_TEXT int hw_report_words(uint32_t w[HW_REPORT_WORDS]) {
    int n = 0;
    w[n++] = HW_REPORT_LAYOUT_V1;
    w[n++] = REG32(0x400D8260u); /* USB_ANALOG_DIGPROG */
    w[n++] = REG32(0x400F8004u); /* SRC_SBMR1 */
    w[n++] = REG32(0x400F801Cu); /* SRC_SBMR2 */
    for (uint32_t off = 0x400u; off <= 0x4F0u; off += 0x10u) w[n++] = OCOTP_SHADOW(off);
    for (unsigned i = 0; i < sizeof(k_fuse_extra) / sizeof(k_fuse_extra[0]); i++) {
        w[n++] = OCOTP_SHADOW(k_fuse_extra[i]);
    }
    static const uint32_t k_gpio[5] COLD_RODATA = {
        0x401B8000u, 0x401BC000u, 0x401C0000u, 0x401C4000u, 0x400C0000u,
    };
    for (int g = 0; g < 5; g++) w[n++] = REG32(k_gpio[g] + 0x08u); /* PSR */
    for (int g = 0; g < 5; g++) w[n++] = REG32(k_gpio[g] + 0x04u); /* GDIR */
    uint32_t map[4] = { 0u, 0u, 0u, 0u };
    codec_i2c_scan(map);
    for (int i = 0; i < 4; i++) w[n++] = map[i];
    uint16_t led[BOARD_LED_SENSE_VALUES];
    board_led_sense(led);
    for (int i = 0; i < BOARD_LED_SENSE_VALUES; i += 2) w[n++] = (uint32_t)led[i] | ((uint32_t)led[i + 1] << 16);
    w[n++] = board_led_alt_detected();
    return n;
}
