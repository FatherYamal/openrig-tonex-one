/* TONEX Pedal board layer (replaces board.c + sdram.c in the Pedal build).
 *
 * Drives NO pins: the One's board.c LED/UI pins are wrong on the Pedal (B0_04/B0_05 are the Pedal's
 * PCM1863 I2C, for one). The Pedal's footswitches A/C, knobs, display and LEDs sit behind the front
 * board's RT1011 (except the blue light above B: GPIO_EMC_41, see board_led_*), so there is nothing to read here yet; footswitch B is wired to BOOT_MODE0 and to
 * GPIO_B0_14, which is now the codec's LRCK, so it is not read either.
 *
 * SDRAM (W9825G6KH on SEMC): brought up unless built with `build_pedal.py --no-sdram` (sdram_pedal.c,
 * self-tested, falls back to "down"). Otherwise the SDRAM API reports "down" (features that need it
 * stay off). Either way the One's SDRAM cold-code window lives in the free top of ITCM (sdram_init).
 *
 * Faults: no LEDs to show a colour, so the handlers record the fault in OCRAM (PEDAL_FAULT_*) and
 * hand the chip back to the ROM serial downloader, where the host can read the record with SDP.
 */
#include "board.h"
#include "codec.h"
#include "sdram.h"
#include "cold.h"
#include "../deps/imxrt.h"

#define PEDAL_LED_BIT (1u << 27)   /* GPIO_EMC_41 = GPIO3_IO27: blue LED above footswitch B */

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

/* Early vector table: until codec_init() installs its own, a fault would land in the ROM's handlers
 * and leave no trace. Same handlers as codec_pedal.c uses. */
static uint32_t g_early_vtor[176] __attribute__((section(".dtcm"), aligned(1024)));

/* Normal (not fast) GPIO for GPIO1-4, as on the One. The only pad set up here is the B LED (EMC_41). */
void board_init_io(void) {
    IOMUXC_GPR_GPR26 = 0; IOMUXC_GPR_GPR27 = 0; IOMUXC_GPR_GPR28 = 0; IOMUXC_GPR_GPR29 = 0;
    GPIO3_DR_CLEAR = PEDAL_LED_BIT;
    IOMUXC_SW_PAD_CTL_PAD_GPIO_EMC_41 = (4u << 3);      /* DSE 4, like the One's LED pads */
    IOMUXC_SW_MUX_CTL_PAD_GPIO_EMC_41 = 5u;             /* ALT5 = GPIO3_IO27 */
    GPIO3_GDIR |= PEDAL_LED_BIT;
    g_early_vtor[0] = 0x2005FF00u;
    for (int i = 1; i < 176; i++) g_early_vtor[i] = (uint32_t)board_unexpected_isr;
    for (int i = 2; i <= 6; i++) g_early_vtor[i] = (uint32_t)board_fault_isr;
    SCB_SHCSR |= (7u << 16);                            /* MemManage/Bus/Usage faults as their own vectors */
    *(volatile uint32_t *)0xE000ED08u = (uint32_t)g_early_vtor;
    __asm__ volatile("dsb\nisb" ::: "memory");
}

/* The one LED the master drives: the blue light above footswitch B on GPIO_EMC_41 (GPIO3_IO27),
 * HIGH = on, external pull-down (found 2026-12-08, probe/rtstep.py). All other LEDs sit behind the
 * RT1011. It stands in for the One's ALT LED: its blue channel, with the One's 6-bit software PWM. */
static uint8_t g_led_blue;   /* 0..63 */

void board_led_set_rgb15(int led, uint8_t r, uint8_t g, uint8_t b) {
    (void)r; (void)g;
    if (led == LED_ALT) g_led_blue = (b > 63u) ? 63u : b;
}

void board_led_pwm_tick(void) {
    uint8_t phase = (uint8_t)((ARM_DWT_CYCCNT >> 12) & 63u);
    if (phase < g_led_blue || g_led_blue >= 63u) GPIO3_DR_SET = PEDAL_LED_BIT; else GPIO3_DR_CLEAR = PEDAL_LED_BIT;
}

void board_led_set(int led, int r, int g, int b) {
    (void)r; (void)g;
    if (led != LED_ALT) return;
    g_led_blue = b ? 63u : 0u;
    if (b) GPIO3_DR_SET = PEDAL_LED_BIT; else GPIO3_DR_CLEAR = PEDAL_LED_BIT;
}

void board_led_color_idx(int led, uint8_t color_idx) {
    static const uint8_t BLUE[8] = { 0u, 63u, 0u, 0u, 30u, 34u, 24u, 0u };   /* the One's palette, blue part */
    board_led_set_rgb15(led, 0u, 0u, BLUE[color_idx & 7u]);
}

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

/* Fault record in OCRAM, below the NAM blob and above the IR pool (read it over SDP after the pedal
 * re-enumerates): magic, kind (1 fault, 2 unexpected IRQ, 3 cold blob missing: PC = check 1..5), IPSR, CFSR, HFSR, BFAR, stacked PC, stacked LR. */
#define PEDAL_FAULT_ADDR  0x2027C800u
#define PEDAL_FAULT_MAGIC 0x544C4650u   /* "PFLT" */

__attribute__((used, noreturn)) void pedal_fault_c(const uint32_t *frame, uint32_t kind) {
    volatile uint32_t *f = (volatile uint32_t *)PEDAL_FAULT_ADDR;
    uint32_t ipsr;
    __asm__ volatile("mrs %0, ipsr" : "=r"(ipsr));
    f[1] = kind;
    f[2] = ipsr;
    f[3] = *(volatile uint32_t *)0xE000ED28u;           /* CFSR */
    f[4] = *(volatile uint32_t *)0xE000ED2Cu;           /* HFSR */
    f[5] = *(volatile uint32_t *)0xE000ED38u;           /* BFAR */
    f[6] = frame[6];                                    /* stacked PC */
    f[7] = frame[5];                                    /* stacked LR */
    f[0] = PEDAL_FAULT_MAGIC;
    board_reboot_to_sdp();
    for (;;) {}
}

/* Naked: pass the exception frame (MSP or PSP) before any prologue touches the stack. */
__attribute__((naked)) void board_fault_isr(void) {
    __asm__ volatile("cpsid i\n tst lr, #4\n ite eq\n mrseq r0, msp\n mrsne r0, psp\n movs r1, #1\n b pedal_fault_c\n");
}
__attribute__((naked)) void board_unexpected_isr(void) {
    __asm__ volatile("cpsid i\n tst lr, #4\n ite eq\n mrseq r0, msp\n mrsne r0, psp\n movs r1, #2\n b pedal_fault_c\n");
}

/* ---- No SDRAM; the cold window lives in the free top of ITCM ----
 * The Pedal linker script (build_pedal.py) moves the One's SDRAM cold window (.text.cold) to ITCM
 * 0x00014000..0x0001FFFF, above .itcm + .noinit_itcm (the build checks they do not overlap). Low OCRAM
 * 0x20200000.. is not free: fx.c keeps its delay / reverb pool there and clears it in dsp_init.
 * The host parks the blob at COLD_STAGING_ADDR (inside the capture pool) and sets COLD_PRELOAD_FLAG_ADDR
 * last, exactly as for the One; sdram_init() copies it up before dsp_init() fills the pool. On a flash
 * boot (boot_stub "FLSH", not installed yet) it copies from flash 0x28000 instead (pedal_cold_src.h). TCM is not
 * cached and is executable, so no cache maintenance or MPU region is needed.
 * SDRAM itself comes up after the copy in an OPENRIG_PEDAL_SDRAM build (the default; pedal_sdram_up, data
 * only). If it fails, or in a --no-sdram build, sdram_ok() stays 0, so SDRAM-only features (looper, freeze,
 * long delays) stay off. */
#define COLD_WIN_BASE 0x00014000u
#define COLD_WIN_SIZE 0x0000C000u
static int g_cold;

__attribute__((noinline))
static void cold_copy_words(volatile uint32_t *dst, const volatile uint32_t *src, uint32_t words) {
    for (uint32_t i = 0; i < words; i++) dst[i] = src[i];
}

/* The Pedal build moves OCRAM code into this window (pedal_cold.py), dsp_init() and the audio path
 * included, so a missing or bad blob must stop here: fault record kind 3, back to the ROM loader. */
__attribute__((noreturn)) static void cold_missing(uint32_t why) {
    uint32_t frame[8] = { 0u, 0u, 0u, 0u, 0u, 0u, why, 0u };   /* "PC" field = which check failed */
    pedal_fault_c(frame, 3u);
}

#define PEDAL_COLD_FLASH_WORD0() (*(const volatile uint32_t *)COLD_FLASH_AHB_ADDR)
#include "pedal_cold_src.h"

int sdram_init(void) {
    g_cold = 0;
    volatile uint32_t *flag = (volatile uint32_t *)COLD_PRELOAD_FLAG_ADDR;
    uint32_t why = 0u;
    uint32_t from = pedal_cold_source(*flag, *(volatile uint32_t *)COLD_FLASH_BOOT_FLAG, &why);
    if (!from) cold_missing(why);                       /* 1: no blob parked, 6: flash slot empty */
    *flag = 0u;
    if ((uint32_t)(uintptr_t)&__cold_start != COLD_WIN_BASE) cold_missing(2u);   /* linked for another window */
    uint32_t words = (uint32_t)(&__cold_end - &__cold_start);
    if (words == 0u || words > COLD_WIN_SIZE / 4u || words > pedal_cold_source_max(from) / 4u) cold_missing(3u);
    volatile uint32_t *dst = (volatile uint32_t *)COLD_WIN_BASE;
    const volatile uint32_t *src = (const volatile uint32_t *)(from == COLD_SRC_FLASH ? COLD_FLASH_AHB_ADDR
                                                                                      : COLD_STAGING_ADDR);
    if (src[0] != COLD_MAGIC) cold_missing(4u);
    cold_copy_words(dst, src, words);
    __asm__ volatile("dsb\nisb" ::: "memory");
    if (dst[0] != COLD_MAGIC || dst[words - 1u] != src[words - 1u]) cold_missing(5u);
    g_cold = 1;
#ifdef OPENRIG_PEDAL_SDRAM
    return pedal_sdram_up();                                /* 0 = down, audio carries on without it */
#else
    return 0;                                               /* SDRAM itself: not available */
#endif
}
#ifndef OPENRIG_PEDAL_SDRAM
int sdram_ok(void) { return 0; }
void *sdram_alloc(size_t bytes) { (void)bytes; return (void *)0; }
size_t sdram_bytes_free(void) { return 0; }
uint32_t sdram_march(uint32_t offset, uint32_t nbytes) { (void)offset; (void)nbytes; return 0xFFFFFFFFu; }
#endif
int cold_code_ready(void) { return g_cold; }
int cold_exec_ping(uint32_t *token_out) {
    if (!g_cold || !token_out) return 0;
    *token_out = cold_ping_token();
    return 1;
}
