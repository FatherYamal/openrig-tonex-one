/* TONEX Pedal build: stand-ins for the One's flash, UI and USB-host modules, so main.c links unchanged.
 *
 * - qspi_ro (--minimal build only): no FlexSPI access at all. Every call reports "not ready" / fails.
 *   qspi_crc32 is real (main.c uses it for in-RAM checks too). The full build defines PEDAL_QSPI_RO and links
 *   the real qspi_ro.c instead, for the read-only stock backup; its write path is compiled out there.
 * - pedal_ui: the Pedal's knobs/footswitches/LEDs are behind the front board's RT1011; only the blue B light
 *   (GPIO_EMC_41) is the master's, and shows run / bypass / tuner.
 * - usb_role / usb_host: device mode only (no USB-host MIDI controllers on the Pedal port yet).
 */
#include <stdint.h>
#include <stddef.h>
#include "qspi_ro.h"
#include "pedal_ui.h"
#include "usb_dev.h"
#include "usb_role.h"
#include "usb_host.h"
#include "tuner.h"

#ifndef PEDAL_QSPI_RO
/* ---- qspi_ro: always "no flash" ---- */
static const qspi_ro_info_t g_qinfo;   /* all zero: ready = 0, openrig_installed = 0 */
static uint8_t g_fcb_zero[512];

int qspi_ro_init(qspi_ro_info_t *out_info) { if (out_info) *out_info = g_qinfo; return 0; }
int qspi_ro_set_mode(uint8_t mode) { (void)mode; return 0; }
uint8_t qspi_ro_get_mode(void) { return 0u; }
void qspi_ro_get_sr(uint8_t out_sr[3]) { out_sr[0] = out_sr[1] = out_sr[2] = 0u; }
int qspi_ro_quick_probe(uint32_t *diff_off, uint32_t *w1, uint32_t *w2) {
    if (diff_off) *diff_off = 0u;
    if (w1) *w1 = 0u;
    if (w2) *w2 = 0u;
    return 0;
}
void qspi_ro_pack_diag(uint8_t out32[32], uint8_t fw_maj, uint8_t fw_min, uint8_t fw_pat, uint8_t tried_mask,
                       uint8_t fail_stage, uint32_t diff_off, uint32_t w1, uint32_t w2) {
    (void)fw_maj; (void)fw_min; (void)fw_pat; (void)tried_mask; (void)fail_stage; (void)diff_off; (void)w1; (void)w2;
    for (int i = 0; i < 32; i++) out32[i] = 0u;
}
void rom_enter_serial_downloader(void) {}
const qspi_ro_info_t *qspi_ro_get_info(void) { return &g_qinfo; }
const uint8_t *qspi_get_fcb_512(void) { return g_fcb_zero; }
int qspi_is_openrig_installed(void) { return 0; }
uint32_t qspi_flash_layout(void) { return QSPI_LAYOUT_NONE; }
int qspi_write_allowed(uint32_t start, uint32_t total) { (void)start; (void)total; return 0; }
int qspi_ro_read(uint32_t offset, uint8_t *dst, uint32_t len) { (void)offset; (void)dst; (void)len; return 0; }
int qspi_write_sector_verified(uint32_t offset, const uint8_t *data, uint32_t len) {
    (void)offset; (void)data; (void)len;
    return 0;   /* never writes */
}
int qspi_sha256_range(uint32_t start, uint32_t len, uint8_t out_digest[32], void (*keepalive_cb)(void)) {
    (void)start; (void)len; (void)out_digest; (void)keepalive_cb;
    return 0;
}
int qspi_sha256_range_stable(uint32_t start, uint32_t len, uint8_t out_digest[32], void (*keepalive_cb)(void),
                             uint32_t *diff_off, uint32_t *w1, uint32_t *w2) {
    (void)start; (void)len; (void)out_digest; (void)keepalive_cb; (void)diff_off; (void)w1; (void)w2;
    return 0;
}
int qspi_ro_sha256_all(uint8_t out_digest[32], void (*keepalive_cb)(void)) { (void)out_digest; (void)keepalive_cb; return 0; }
int qspi_ro_sha256_all_stable(uint8_t out_digest[32], void (*keepalive_cb)(void),
                              uint32_t *diff_off, uint32_t *w1, uint32_t *w2) {
    (void)out_digest; (void)keepalive_cb; (void)diff_off; (void)w1; (void)w2;
    return 0;
}
uint32_t qspi_crc32_update(uint32_t state, const uint8_t *data, uint32_t len) {
    for (uint32_t i = 0; i < len; i++) {
        state ^= data[i];
        for (int k = 0; k < 8; k++) state = (state >> 1) ^ (0xEDB88320u & (0u - (state & 1u)));
    }
    return state;
}
uint32_t qspi_crc32(const uint8_t *data, uint32_t len) { return ~qspi_crc32_update(0xFFFFFFFFu, data, len); }
#endif /* !PEDAL_QSPI_RO */

/* ---- pedal_ui: no controls on the master MCU; only the blue B light (board_pedal.c, as LED_ALT) ----
 * On = running, effects on. Off = bypass. Blinking = tuner. A flash (knob / CC / editor activity)
 * shows as a short dark gap. */
static uint8_t g_flash;
void pedal_ui_init(const pedal_ui_host_t *host, const board_controls_t *initial_ctrl) { (void)host; (void)initial_ctrl; }
void pedal_ui_tick(const board_controls_t *cur, uint32_t tick_count, int skip_leds) {
    (void)cur;
    if (g_flash) g_flash--;
    if (skip_leds) return;
    const dsp_state_t *st = dsp_state();
    uint8_t b;
    if (g_flash) b = 0u;
    else if (tuner_state()->active) b = ((tick_count / 25u) & 1u) ? 63u : 0u;
    else b = st->bypass ? 0u : 63u;
    board_led_set_rgb15(LED_ALT, 0u, 0u, b);
}
void pedal_ui_flash_led(int led, uint8_t ticks) { if (led == LED_ALT && ticks > g_flash) g_flash = ticks; }
void pedal_ui_flash_all(uint8_t ticks) { if (ticks > g_flash) g_flash = ticks; }
int pedal_ui_alt_held(void) { return 0; }
void pedal_ui_mark_alt_learned(void) {}

/* ---- USB: device role only ---- */
void usb_role_init(usb_audio_rx_cb_t on_audio_rx, usb_audio_tx_cb_t on_audio_tx,
                   usb_midi_rx_cb_t on_pc_midi, usb_host_midi_cb_t on_controller_midi) {
    (void)on_controller_midi;
    usb_dev_init(on_audio_rx, on_audio_tx, on_pc_midi);
}
void usb_role_poll(void) { usb_dev_poll(); }
int usb_role_is_host(void) { return 0; }

static const usb_host_info_t g_hinfo;
const usb_host_info_t *usb_host_info(void) { return &g_hinfo; }
uint32_t usb_host_midi_generation(void) { return 0u; }
int usb_host_midi_send(uint8_t cin, uint8_t b0, uint8_t b1, uint8_t b2) { (void)cin; (void)b0; (void)b1; (void)b2; return 0; }
