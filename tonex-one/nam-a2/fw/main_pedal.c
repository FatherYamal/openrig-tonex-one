/* TONEX Pedal firmware entry (first port step, RAM boot only): guitar -> PCM1863 dual-gain input ->
 * OpenRig DSP (NAM A2-Lite + FX) -> USB Audio IN to the computer. The PCM1789 output is fed but silent
 * until its control pins are found. No flash access at all: no qspi_ro, no autosave, no persisted presets.
 *
 * Differences from the One's main.c: no LEDs/knobs/UI (they are behind the front board's RT1011), no
 * USB host role, no SDRAM, and only one SysEx command: REBOOT_TO_SDP (F0 7D 4E 32 7F 53 44 50 F7), so
 * the build script can return the pedal to the ROM loader without a power cycle.
 */
#include <stdint.h>
#include <stddef.h>
#include "../deps/imxrt.h"
#include "board.h"
#include "codec.h"
#include "codec_pedal.h"
#include "usb_dev.h"
#include "dsp.h"
#include "sdram.h"

extern uint32_t __itcm_start, __itcm_end, __itcm_lma;
extern uint32_t __data_start, __data_end, __data_lma;
extern uint32_t __bss_start, __bss_end;

__attribute__((section(".itcm")))
void *memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if ((((uintptr_t)d | (uintptr_t)s) & 3u) == 0u) {
        uint32_t *dw = (uint32_t *)d;
        const uint32_t *sw = (const uint32_t *)s;
        while (n >= 4u) { *dw++ = *sw++; n -= 4u; }
        d = (uint8_t *)dw;
        s = (const uint8_t *)sw;
    }
    while (n--) *d++ = *s++;
    return dst;
}

__attribute__((section(".itcm")))
void *memset(void *dst, int c, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    uint8_t b = (uint8_t)c;
    if (((uintptr_t)d & 3u) == 0u && n >= 4u) {
        uint32_t w = (uint32_t)b;
        w |= (w << 8);
        w |= (w << 16);
        uint32_t *dw = (uint32_t *)d;
        while (n >= 4u) { *dw++ = w; n -= 4u; }
        d = (uint8_t *)dw;
    }
    while (n--) *d++ = b;
    return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *p = (const uint8_t *)a, *q = (const uint8_t *)b;
    while (n--) {
        if (*p != *q) return (int)*p - (int)*q;
        p++; q++;
    }
    return 0;
}

/* Status block in OCRAM for SDP reads after the run (next to the fault record of board_pedal.c). */
#define PEDAL_STATUS ((volatile uint32_t *)0x2027C900u)
enum { ST_MAGIC, ST_STAGE, ST_LOOPS, ST_BLOCKS, ST_G_Q16, ST_CAL_N, ST_SWITCHES, ST_USB_CFG,
       ST_RX_FRAMES, ST_RX_OVR, ST_I2C_OK, ST_PLL, ST_IN_PK, ST_OUT_PK, ST_SLOT_MASK, ST_N };

/* Minimal SysEx: only REBOOT_TO_SDP */
static const uint8_t REBOOT_SDP[9] = { 0xF0, 0x7D, 0x4E, 0x32, 0x7F, 0x53, 0x44, 0x50, 0xF7 };
static uint8_t g_sx[16];
static uint32_t g_sx_len;
static volatile uint8_t g_reboot_req;

static void sx_byte(uint8_t b) {
    if (b == 0xF0u) g_sx_len = 0u;
    if (g_sx_len < sizeof(g_sx)) g_sx[g_sx_len++] = b;
    if (b == 0xF7u) {
        if (g_sx_len == sizeof(REBOOT_SDP) && memcmp(g_sx, REBOOT_SDP, sizeof(REBOOT_SDP)) == 0) g_reboot_req = 1u;
        g_sx_len = 0u;
    }
}

static void on_midi_rx(uint8_t cin, uint8_t b0, uint8_t b1, uint8_t b2) {
    switch (cin & 0x0Fu) {
    case 0x4: sx_byte(b0); sx_byte(b1); sx_byte(b2); break;   /* SysEx starts / continues */
    case 0x5: sx_byte(b0); break;                             /* ends with 1 byte */
    case 0x6: sx_byte(b0); sx_byte(b1); break;                /* ends with 2 bytes */
    case 0x7: sx_byte(b0); sx_byte(b1); sx_byte(b2); break;   /* ends with 3 bytes */
    default: break;
    }
}

/* Must be the first code in the image: the IVT entry is BASE + 0x41 (link_fw.ld KEEPs .text.startup first). */
__attribute__((section(".text.startup"), naked))
void _start(void) {
    __asm__ volatile(
        "ldr r0, =0xE000ED88\n"   /* CPACR: CP10/CP11 full access */
        "ldr r1, [r0]\n"
        "orr r1, r1, #0x00F00000\n"
        "str r1, [r0]\n"
        "dsb\n"
        "isb\n"
        "vmrs r1, fpscr\n"
        "orr  r1, r1, #0x03000000\n"   /* FZ + DN */
        "vmsr fpscr, r1\n"
        "ldr r0, =0x400AC044\n"   /* GPR17: 128 KB ITCM + 384 KB DTCM, as on the One */
        "ldr r1, =0xFFAAAAAA\n"
        "str r1, [r0]\n"
        "ldr r0, =0x400AC040\n"   /* GPR16 */
        "ldr r1, [r0]\n"
        "orr r1, r1, #0x07\n"
        "str r1, [r0]\n"
        "dsb\n"
        "isb\n"
        "ldr sp, =0x2005FF00\n"
        "bl fw_main\n"
        "b .\n"
    );
}

void fw_main(void) {
    uint32_t *dst = &__itcm_start, *src = &__itcm_lma;
    while (dst < &__itcm_end) *dst++ = *src++;
    dst = &__data_start; src = &__data_lma;
    while (dst < &__data_end) *dst++ = *src++;
    dst = &__bss_start;
    while (dst < &__bss_end) *dst++ = 0u;
    __asm__ volatile("dsb\nisb" ::: "memory");

    volatile uint32_t *st = PEDAL_STATUS;
    for (int i = 0; i < ST_N; i++) st[i] = 0u;
    st[ST_MAGIC] = 0x31445050u;   /* "PPD1" */
    st[ST_STAGE] = 1u;

    board_init_clocks_600mhz();
    board_init_io();
    st[ST_STAGE] = 2u;

    (void)sdram_init();          /* copies the cold code into low OCRAM (board_pedal.c); before dsp_init */
    dsp_init();
    st[ST_STAGE] = 3u;
    st[ST_SLOT_MASK] = dsp_valid_slot_mask();

    usb_dev_init(dsp_on_usb_audio_rx, dsp_on_usb_audio_tx, on_midi_rx);
    st[ST_STAGE] = 4u;

    codec_init();
    codec_unmute();
    st[ST_STAGE] = 5u;
    st[ST_I2C_OK] = codec_stats()->i2c_ok;
    st[ST_PLL] = codec_stats()->pll_locked;

    uint32_t last = board_cycles();
    for (;;) {
        usb_dev_poll();
        st[ST_LOOPS]++;
        if (codec_rx_available() >= DSP_BLOCK_SIZE) {
            float hw_l[DSP_BLOCK_SIZE], hw_r[DSP_BLOCK_SIZE];
            float dac_l[DSP_BLOCK_SIZE], dac_r[DSP_BLOCK_SIZE];
            codec_read_48(hw_l, hw_r);
            dsp_process_hw_block(hw_l, hw_r, dac_l, dac_r);
            codec_write_48(dac_l, dac_r);
            st[ST_BLOCKS]++;
        } else {
            dsp_background_step();
        }

        uint32_t now = board_cycles();
        if ((uint32_t)(now - last) >= 60000000u) {          /* 10 Hz status */
            last = now;
            const codec_dualgain_t *dg = codec_pedal_dualgain();
            const codec_stats_t *cs = codec_stats();
            float in_pk, out_pk;
            dsp_take_peaks(&in_pk, &out_pk);
            st[ST_G_Q16] = (uint32_t)dg->gain_q16;
            st[ST_CAL_N] = dg->cal_samples | (dg->calibrated << 31);
            st[ST_SWITCHES] = dg->switches;
            st[ST_USB_CFG] = usb_dev_stats()->configured;
            st[ST_RX_FRAMES] = cs->rx_frames;
            st[ST_RX_OVR] = cs->rx_overruns;
            st[ST_IN_PK] = (uint32_t)(in_pk * 1000000.0f);
            st[ST_OUT_PK] = (uint32_t)(out_pk * 1000000.0f);
        }
        if (g_reboot_req) {
            st[ST_STAGE] = 90u;
            usb_midi_flush_tx(20u);
            board_reboot_to_sdp();
        }
    }
}
