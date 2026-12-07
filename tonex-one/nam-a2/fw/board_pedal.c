/* TONEX Pedal board layer (replaces board.c + sdram.c in the Pedal build).
 *
 * Drives NO pins: the One's board.c LED/UI pins are wrong on the Pedal (B0_04/B0_05 are the Pedal's
 * PCM1863 I2C, for one). The Pedal's footswitches A/C, knobs, display and LEDs sit behind the front
 * board's RT1011, so there is nothing to read here yet; footswitch B is wired to BOOT_MODE0 and to
 * GPIO_B0_14, which is now the codec's LRCK, so it is not read either.
 *
 * SDRAM (W9825G6KH on SEMC) is not brought up: its pins are not verified on the Pedal. The SDRAM
 * API reports "down" (features that need it stay off) and cold code is linked into OCRAM
 * (OPENRIG_NO_COLD), so cold_code_ready() is 1.
 *
 * Faults: no LEDs to show a colour, so the handlers record the fault in OCRAM (PEDAL_FAULT_*) and
 * hand the chip back to the ROM serial downloader, where the host can read the record with SDP.
 */
#include "board.h"
#include "codec.h"
#include "sdram.h"
#include "cold.h"
#include "../deps/imxrt.h"

static void disable_watchdogs(void) {
    if (WDOG1_WCR & WDOG_WCR_WDE) WDOG1_WCR &= ~WDOG_WCR_WDE;
    if (WDOG2_WCR & WDOG_WCR_WDE) WDOG2_WCR &= ~WDOG_WCR_WDE;
    if (WDOG3_CS & (1u << 7)) {
        WDOG3_CNT = 0xD928C520u;
        WDOG3_TOVAL = 0xFFFFu;
        WDOG3_CS = (WDOG3_CS & ~(1u << 7)) | (1u << 5);
    }
}

/* Same as the One (board.c): clocks only, no pads. RT1061DVL6B is rated for 600 MHz. */
void board_init_clocks_600mhz(void) {
    disable_watchdogs();
    CCM_CCGR0 = 0xFFFFFFFFu; CCM_CCGR1 = 0xFFFFFFFFu; CCM_CCGR2 = 0xFFFFFFFFu;
    CCM_CCGR3 = 0xFFFFFFFFu; CCM_CCGR4 = 0xFFFFFFFFu; CCM_CCGR5 = 0xFFFFFFFFu;
    CCM_CCGR6 = 0xFFFFFFFFu;

    SCB_CACHE_ICIALLU = 0;
    __asm__ volatile("dsb\nisb" ::: "memory");
    SCB_CCR |= SCB_CCR_IC;
    __asm__ volatile("dsb\nisb" ::: "memory");

    DCDC_REG3 = (DCDC_REG3 & ~0x1Fu) | 0x12u;          /* VDD_SOC 1.25 V for 600 MHz */
    while (!(DCDC_REG0 & (1u << 31))) {}

    CCM_ANALOG_PLL_ARM_SET = CCM_ANALOG_PLL_ARM_BYPASS;
    while (CCM_CDHIPR & 0x10000u) {}
    CCM_CACRR = 1u;
    while (CCM_CDHIPR & 0x10000u) {}
    CCM_ANALOG_PLL_ARM = CCM_ANALOG_PLL_ARM_BYPASS | CCM_ANALOG_PLL_ARM_ENABLE | CCM_ANALOG_PLL_ARM_DIV_SELECT(100);
    while (!(CCM_ANALOG_PLL_ARM & CCM_ANALOG_PLL_ARM_LOCK)) {}
    CCM_ANALOG_PLL_ARM_CLR = CCM_ANALOG_PLL_ARM_BYPASS;

    CCM_CSCMR1 = (CCM_CSCMR1 & ~0x7Fu) | (1u << 6);     /* PIT on 24 MHz */
    PIT_MCR = 0;

    ARM_DEMCR |= ARM_DEMCR_TRCENA;
    ARM_DWT_CTRL |= ARM_DWT_CTRL_CYCCNTENA;
}

void board_delay_ms(uint32_t ms) {
    while (ms--) {
        PIT_TCTRL0 = 0;
        PIT_LDVAL0 = 24000u - 1u;
        PIT_TFLG0 = 1;
        PIT_TCTRL0 = 1;
        while (!(PIT_TFLG0 & 1u)) {}
    }
    PIT_TCTRL0 = 0;
}

/* Normal (not fast) GPIO for GPIO1-4, as on the One; no pad is touched. */
void board_init_io(void) {
    IOMUXC_GPR_GPR26 = 0; IOMUXC_GPR_GPR27 = 0; IOMUXC_GPR_GPR28 = 0; IOMUXC_GPR_GPR29 = 0;
}

/* No LEDs on the master MCU */
void board_led_set(int led, int r, int g, int b) { (void)led; (void)r; (void)g; (void)b; }
void board_led_set_rgb15(int led, uint8_t r, uint8_t g, uint8_t b) { (void)led; (void)r; (void)g; (void)b; }
void board_led_color_idx(int led, uint8_t color_idx) { (void)led; (void)color_idx; }
void board_led_pwm_tick(void) {}

/* Knobs at noon, volume at 3/4, nothing pressed (the controls live behind the RT1011). */
void board_read_controls(board_controls_t *out) {
    out->bass = 0.5f; out->mid = 0.5f; out->treble = 0.5f; out->volume = 0.75f;
    out->stomp_pressed = 0;
    out->alt_pressed = 0;
}

static void board_rom_boot(uint32_t arg) {
    codec_shutdown();
    USB1_USBCMD &= ~USB_USBCMD_RS;                      /* host sees the device go */
    board_delay_ms(60);
    for (uint32_t i = 0; i < 8u; i++) {
        ((volatile uint32_t *)0xE000E180u)[i] = 0xFFFFFFFFu;
        ((volatile uint32_t *)0xE000E280u)[i] = 0xFFFFFFFFu;
    }
    *(volatile uint32_t *)0xE000E010u = 0u;
    *(volatile uint32_t *)0xE000ED08u = 0x00200000u;
    __asm__ volatile("dsb\nisb" ::: "memory");
    {
        typedef struct { uint32_t version; const char *copyright; void (*runBootloader)(void *arg); } tree_t;
        const tree_t *tree = *(const tree_t *const *)0x0020001Cu;
        static uint32_t rom_arg;
        if (tree && tree->runBootloader) {
            rom_arg = arg;
            tree->runBootloader(&rom_arg);
        }
    }
    __asm__ volatile("dsb" ::: "memory");
    SCB_AIRCR = 0x05FA0004u;
    __asm__ volatile("dsb\nisb" ::: "memory");
    for (;;) {}
}

void board_reboot_to_sdp(void) { board_rom_boot(0xEB110000u); }
void board_reboot_to_flash(void) { board_rom_boot(0xEB000000u); }

/* Fault record in OCRAM, below the NAM blob and above the IR pool: magic, kind, IPSR, CFSR, HFSR, BFAR,
 * then the stacked PC and LR of the faulting context. Read it over SDP after the pedal re-enumerates. */
#define PEDAL_FAULT_ADDR  0x2027C800u
#define PEDAL_FAULT_MAGIC 0x544C4650u   /* "PFLT" */

static void fault_record(uint32_t kind) {
    volatile uint32_t *f = (volatile uint32_t *)PEDAL_FAULT_ADDR;
    uint32_t ipsr, sp;
    __asm__ volatile("mrs %0, ipsr" : "=r"(ipsr));
    __asm__ volatile("mrs %0, msp" : "=r"(sp));
    f[1] = kind;
    f[2] = ipsr;
    f[3] = *(volatile uint32_t *)0xE000ED28u;           /* CFSR */
    f[4] = *(volatile uint32_t *)0xE000ED2Cu;           /* HFSR */
    f[5] = *(volatile uint32_t *)0xE000ED38u;           /* BFAR */
    f[6] = sp;
    f[0] = PEDAL_FAULT_MAGIC;
}

void board_fault_isr(void)      { __asm__ volatile("cpsid i" ::: "memory"); fault_record(1u); board_reboot_to_sdp(); }
void board_unexpected_isr(void) { __asm__ volatile("cpsid i" ::: "memory"); fault_record(2u); board_reboot_to_sdp(); }

/* ---- SDRAM down, cold code in OCRAM ---- */
int sdram_init(void) { return 0; }
int sdram_ok(void) { return 0; }
void *sdram_alloc(size_t bytes) { (void)bytes; return (void *)0; }
size_t sdram_bytes_free(void) { return 0; }
uint32_t sdram_march(uint32_t offset, uint32_t nbytes) { (void)offset; (void)nbytes; return 0xFFFFFFFFu; }
int cold_code_ready(void) { return 1; }
uint32_t cold_ping_token(void) {
    uint32_t pc;
    __asm__ volatile("mov %0, pc" : "=r"(pc));
    return pc;
}
int cold_exec_ping(uint32_t *token_out) { if (token_out) *token_out = cold_ping_token(); return 2; }
