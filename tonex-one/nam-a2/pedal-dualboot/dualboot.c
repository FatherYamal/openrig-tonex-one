/* TONEX Pedal dual boot loader (XIP from flash 0x60E00000, reached through IK's own IVT at 0x1000 whose
 * entry word is changed from 0x60002000 to 0x60E00000; IK's FCB, EKIB/EPRDB, DCD and code stay as they are).
 *
 * The ROM has already run IK's FCB, BEE key blobs and DCD when it jumps here. The loader:
 *   1. records what the ROM left (BEE, APC regions, VTOR, reset reason, IK's vector words) at RES_BASE;
 *   2. picks a target by the config word (mode):
 *        MODE_PROBE   record, then enter the ROM serial downloader (host reads RES_BASE over SDP);
 *        MODE_SELECT  blue light above B blinks for window_ms; B pressed (debounced) in the window = IK,
 *                     otherwise OpenRig;
 *        MODE_IK      always IK;   MODE_OPENRIG  always OpenRig;
 *   3. IK: undo its own pad / GPIO / timer changes, VTOR = IK's vector table, MSP and PC from it (as the ROM);
 *      OpenRig: copy firmware + NAMB as boot_stub.c does, park the cold blob as build_pedal.py does
 *      (COLD_STAGING_ADDR + preload flag), stamp "FLSH", jump to the firmware entry.
 * A bad OpenRig payload (magic / checksum) falls back to IK; an implausible IK vector to OpenRig; both bad: SDP.
 * Nothing is written to flash. No IK code is read except the two vector words it is entered through.
 */
#include "common.h"

#define RES_BASE 0x20230000u
#define RES ((volatile uint32_t *)RES_BASE)

typedef struct {
    uint32_t magic;        /* 'DBCF' */
    uint32_t mode;
    uint32_t window_ms;
    uint32_t ik_vectors;   /* IK's IVT entry as found in its IVT (0x60002000) */
    uint32_t meta;         /* AHB address of the OpenRig payload header */
} dbcfg_t;

enum { MODE_PROBE = 0, MODE_SELECT = 1, MODE_IK = 2, MODE_OPENRIG = 3 };

__attribute__((section(".dbcfg"), used))
const volatile dbcfg_t g_cfg = { 0x46434244u, MODE_PROBE, 1500u, 0x60002000u, 0x60E10000u };

typedef struct {
    uint32_t magic;        /* 'DBOR' */
    uint32_t fw_src, fw_dst, fw_len;
    uint32_t namb_src, namb_dst, namb_len;
    uint32_t entry;
    uint32_t cold_src, cold_len;
    uint32_t sum;          /* sum32 of the words of fw, namb and cold */
} dbmeta_t;

/* OpenRig RAM-boot hand-over (build_pedal.py / cold.h / boot_stub.c) */
#define COLD_STAGING_ADDR      0x20260000u
#define COLD_STAGING_MAX       (0x2027D000u - COLD_STAGING_ADDR)
#define COLD_PRELOAD_FLAG_ADDR 0x2027C020u
#define COLD_MAGIC             0x444C4F43u
#define FLSH_ADDR              0x2027FFE0u
#define FLSH_MAGIC             0x464C5348u
#define OR_STATUS_ADDR         0x2027C900u
#define OR_FAULT_ADDR          0x2027C800u
#define OR_SDRAM_REC_ADDR      0x2027C880u

/* Pads / GPIO */
#define MUX_AD_B1_05  0x401F8110u   /* B switch, pressed = 0 (GPIO1_IO21) */
#define MUX_AD_B0_04  0x401F80CCu   /* BOOT_MODE0 = B, pressed = 1 (GPIO1_IO04) */
#define MUX_EMC_41    0x401F80B8u   /* blue light above B (GPIO3_IO27, high = on) */
#define PAD_EMC_41    0x401F82A8u
#define GPIO1         0x401B8000u
#define GPIO3         0x401C0000u
#define GPIO6         0x42000000u
#define GPIO8         0x42008000u
#define GPR26         0x400AC068u
#define GPR28         0x400AC070u
#define CCGR1         0x400FC06Cu
#define GPT1          0x401EC000u

enum {
    R_MAGIC, R_MODE, R_PATH, R_WHY, R_VTOR, R_MSP, R_PRIMASK, R_CONTROL,
    R_SBMR1, R_SBMR2, R_SRSR, R_BEE_CTRL, R_BEE_OFF0, R_BEE_OFF1, R_BEE_STATUS, R_BEE_R1TOP,
    R_BEE_R1BOT, R_GPR11, R_GPR18, /* .. R_GPR18 + 7 = GPR25 */ R_GPR26 = R_GPR18 + 8, R_GPR27, R_GPR28, R_GPR29,
    R_IKSP, R_IKPC, R_IVT0, R_IVT1, R_IVTDCD, R_WDOG1, R_WDOG2, R_RTWDOG,
    R_CYC_10MS, R_CACRR, R_CBCDR, R_CBCMR, R_PLLARM, R_BSAMPLES, R_BPRESSED, R_B04,
    R_META, R_METASUM, R_CALCSUM, R_FLEXSPI_MCR0, R_FLEXSPI_AHBCR, R_SELF0, R_GPR14, R_GPR16, R_GPR17, R_END
};

static uint32_t mrs_msp(void) { uint32_t v; __asm__ volatile("mrs %0, msp" : "=r"(v)); return v; }
static uint32_t mrs_primask(void) { uint32_t v; __asm__ volatile("mrs %0, primask" : "=r"(v)); return v; }
static uint32_t mrs_control(void) { uint32_t v; __asm__ volatile("mrs %0, control" : "=r"(v)); return v; }

/* ---- 1 MHz time base on GPT1 from the 24 MHz oscillator (restored before leaving) ---- */
static uint32_t g_ccgr1;
static void gpt_start(void) {
    g_ccgr1 = REG32(CCGR1);
    REG32(CCGR1) = g_ccgr1 | (3u << 20) | (3u << 22);
    REG32(GPT1 + 0x00) = 0u;
    REG32(GPT1 + 0x00) = 1u << 15;                          /* SWR */
    for (uint32_t i = 0; i < 100000u && (REG32(GPT1) & (1u << 15)); i++) {}
    REG32(GPT1 + 0x04) = (11u << 12) | 1u;                  /* 24 MHz / 12 / 2 = 1 MHz */
    REG32(GPT1 + 0x00) = (1u << 10) | (5u << 6) | (1u << 1); /* EN_24M, CLKSRC 24M, ENMOD */
    REG32(GPT1 + 0x00) |= 1u;
}
static uint32_t us_now(void) { return REG32(GPT1 + 0x24); }
static void gpt_stop(void) {
    REG32(GPT1 + 0x00) = 0u;
    REG32(GPT1 + 0x00) = 1u << 15;
    for (uint32_t i = 0; i < 100000u && (REG32(GPT1) & (1u << 15)); i++) {}
    REG32(GPT1 + 0x04) = 0u;
    REG32(CCGR1) = g_ccgr1;
}

/* GPIO1/3 may be routed to the fast GPIO6/8 by IOMUXC_GPR26/28 (IK's DCD could do that). */
static uint32_t gpio1_psr(void) {
    return (REG32(GPR26) & (1u << 21)) ? REG32(GPIO6 + 8u) : REG32(GPIO1 + 8u);
}
static uint32_t gpio3_base(void) { return (REG32(GPR28) & (1u << 27)) ? GPIO8 : GPIO3; }

static uint32_t sum32(const volatile uint32_t *p, uint32_t bytes) {
    uint32_t s = 0u;
    for (uint32_t i = 0; i < bytes / 4u; i++) s += p[i];
    return s;
}

static void copy32(uint32_t dst, uint32_t src, uint32_t bytes) {
    volatile uint32_t *d = (volatile uint32_t *)dst;
    const volatile uint32_t *s = (const volatile uint32_t *)src;
    for (uint32_t i = 0; i < bytes / 4u; i++) d[i] = s[i];
}

static int ik_plausible(uint32_t sp, uint32_t pc) {
    int sp_ok = (sp & 0xFFF00000u) == 0x20000000u || (sp & 0xFFF80000u) == 0x20200000u;
    int pc_ok = (pc & 1u) && pc >= 0x60002000u && pc < 0x60AE0000u;
    return sp_ok && pc_ok;
}

static int meta_ok(const volatile dbmeta_t *m) {
    if (m->magic != 0x524F4244u) return 0;
    if (m->fw_dst != 0x20220040u || m->fw_len == 0u || m->fw_len > 0x21800u - 0x40u || (m->fw_len & 3u)) return 0;
    if (m->namb_dst != 0x2027D000u || m->namb_len > 0x2000u || (m->namb_len & 3u)) return 0;
    if (m->cold_len == 0u || m->cold_len > COLD_STAGING_MAX || (m->cold_len & 3u)) return 0;
    if (m->entry != 0x20220041u) return 0;
    uint32_t lo = 0x60E00000u, hi = 0x60F00000u;
    if (m->fw_src < lo || m->fw_src + m->fw_len > hi || m->namb_src < lo || m->namb_src + m->namb_len > hi ||
        m->cold_src < lo || m->cold_src + m->cold_len > hi) return 0;
    return 1;
}

/* Test 1 (2026-12-09): the ROM enters an image with VTOR still at its own table (0x00200000), MSP and PC from
 * the image's vector table, PRIMASK 0; IK gets exactly that. */
__attribute__((noreturn)) static void go_ik(uint32_t sp, uint32_t pc, uint32_t primask, uint32_t vtor) {
    __asm__ volatile("cpsid i" ::: "memory");
    REG32(0xE000E010u) = 0u;                         /* SysTick off */
    REG32(0xE0001000u) &= ~1u;                       /* DWT CYCCNT off (dwt_on in probe mode only) */
    REG32(0xE000ED08u) = vtor;                       /* VTOR as the ROM left it */
    __asm__ volatile("dsb\nisb\nmsr msp, %0\nmsr primask, %2\nbx %1" :: "r"(sp), "r"(pc), "r"(primask) : "memory");
    for (;;) {}
}

/* BEE stays on for OpenRig too. Test 1b (2026-12-09): with BEE_CTRL enable cleared (not locked), an AHB read
 * of IK's protected range (IOMUXC_GPR18/19 = 0x60002800..0x60088C00) is a precise bus fault (BFAR 0x60004000).
 * OpenRig must read that range with FlexSPI IP commands (raw), never over AHB (decrypted, or a fault). */
/* IK's DCD (flash 0x1030) sets CCM_CBCDR = 0x10D40 (AHB_PODF 3 = core / 4, IPG_PODF 1) and CCM_ANALOG_PFD_528 =
 * 0x001D0000 (PFD2 29 for its SEMC, PFD0/1/3 fractions 0). OpenRig's board_init raises the ARM PLL but keeps
 * the ROM's AHB divider, so after IK's DCD it ran at ~150 MHz instead of 600 (audio broke up, 2026-12-09).
 * Put back the reset dividers (AHB /1, IPG /4) and the PFD0/1/3 reset fractions; PFD2 stays at 29. */
static void undo_ik_dcd_clocks(void) {
    uint32_t c = REG32(0x400FC014u);                     /* CCM_CBCDR */
    c = (c & ~(3u << 8)) | (3u << 8);                    /* IPG_PODF /4 first: IPG never above 150 MHz */
    REG32(0x400FC014u) = c;
    c &= ~(7u << 10);                                    /* AHB_PODF /1 */
    REG32(0x400FC014u) = c;
    for (uint32_t i = 0; i < 1000000u && (REG32(0x400FC048u) & (1u << 1)); i++) {}   /* CDHIPR AHB_PODF_BUSY */
    uint32_t pfd = REG32(0x400D8100u);                   /* CCM_ANALOG_PFD_528 */
    REG32(0x400D8100u) = (pfd & 0x00FF0000u) | 0x1000101Bu;       /* PFD3 0x10, PFD1 0x10, PFD0 0x1B */
}

__attribute__((noreturn)) static void go_openrig(const volatile dbmeta_t *m) {
    __asm__ volatile("cpsid i" ::: "memory");
    undo_ik_dcd_clocks();
    REG32(OR_FAULT_ADDR) = 0u;
    REG32(OR_STATUS_ADDR) = 0u;
    REG32(OR_SDRAM_REC_ADDR) = 0u;
    REG32(COLD_PRELOAD_FLAG_ADDR) = 0u;
    copy32(COLD_STAGING_ADDR, m->cold_src, m->cold_len);
    copy32(m->namb_dst, m->namb_src, m->namb_len);
    copy32(m->fw_dst, m->fw_src, m->fw_len);
    REG32(COLD_PRELOAD_FLAG_ADDR) = COLD_MAGIC;
    REG32(FLSH_ADDR) = FLSH_MAGIC;
    REG32(0xE000E010u) = 0u;
    __asm__ volatile("dsb\nisb" ::: "memory");
    REG32(0xE000EF50u) = 0u;                         /* ICIALLU */
    __asm__ volatile("dsb\nisb\nbx %0" :: "r"(m->entry) : "memory");
    for (;;) {}
}

__attribute__((section(".text.entry"), used, noreturn))
void dualboot_entry(void) {
    uint32_t vtor0 = REG32(0xE000ED08u), msp0 = mrs_msp(), pm0 = mrs_primask(), ctl0 = mrs_control();
    __asm__ volatile("cpsid i" ::: "memory");
    uint32_t mode = g_cfg.magic == 0x46434244u ? g_cfg.mode : MODE_PROBE;

    for (uint32_t i = 0; i < R_END; i++) RES[i] = 0u;
    RES[R_MODE] = mode;
    RES[R_VTOR] = vtor0; RES[R_MSP] = msp0; RES[R_PRIMASK] = pm0; RES[R_CONTROL] = ctl0;
    RES[R_SBMR1] = REG32(0x400F8004u); RES[R_SBMR2] = REG32(0x400F801Cu); RES[R_SRSR] = REG32(0x400F8008u);
    /* BEE: control / status / region registers only (its key and nonce registers are write-only) */
    RES[R_BEE_CTRL] = REG32(0x403EC000u); RES[R_BEE_OFF0] = REG32(0x403EC004u);
    RES[R_BEE_OFF1] = REG32(0x403EC008u); RES[R_BEE_STATUS] = REG32(0x403EC01Cu);
    RES[R_BEE_R1TOP] = REG32(0x403EC040u); RES[R_BEE_R1BOT] = REG32(0x403EC044u);
    RES[R_GPR11] = REG32(0x400AC02Cu);
    for (uint32_t i = 0; i < 8u; i++) RES[R_GPR18 + i] = REG32(0x400AC048u + 4u * i);
    for (uint32_t i = 0; i < 4u; i++) RES[R_GPR26 + i] = REG32(GPR26 + 4u * i);
    RES[R_IVT0] = REG32(0x60001000u); RES[R_IVT1] = REG32(0x60001004u); RES[R_IVTDCD] = REG32(0x6000100Cu);
    RES[R_WDOG1] = REG16(0x400B8000u); RES[R_WDOG2] = REG16(0x400D0000u); RES[R_RTWDOG] = REG32(0x400BC000u);
    RES[R_CACRR] = REG32(0x400FC010u); RES[R_CBCDR] = REG32(0x400FC014u); RES[R_CBCMR] = REG32(0x400FC018u);
    RES[R_PLLARM] = REG32(0x400D8000u);
    RES[R_FLEXSPI_MCR0] = REG32(0x402A8000u); RES[R_FLEXSPI_AHBCR] = REG32(0x402A800Cu);
    RES[R_SELF0] = REG32(0x60E00000u);
    RES[R_GPR14] = REG32(0x400AC038u); RES[R_GPR16] = REG32(0x400AC040u); RES[R_GPR17] = REG32(0x400AC044u);
    uint32_t iksp = REG32(g_cfg.ik_vectors), ikpc = REG32(g_cfg.ik_vectors + 4u);
    RES[R_IKSP] = iksp; RES[R_IKPC] = ikpc;
    RES[R_MAGIC] = 0x31474244u; /* DBG1: header recorded */

    const volatile dbmeta_t *m = (const volatile dbmeta_t *)g_cfg.meta;
    int ik_ok = ik_plausible(iksp, ikpc);
    int or_ok = meta_ok(m);
    RES[R_META] = m->magic;
    if (or_ok) {
        RES[R_METASUM] = m->sum;
        RES[R_CALCSUM] = sum32((const volatile uint32_t *)m->fw_src, m->fw_len) +
                         sum32((const volatile uint32_t *)m->namb_src, m->namb_len) +
                         sum32((const volatile uint32_t *)m->cold_src, m->cold_len);
        or_ok = RES[R_CALCSUM] == m->sum;
    }

    if (mode == MODE_PROBE) {
        probe_enter();
        wdog_off();
        dwt_on();
        gpt_start();
        uint32_t c0 = REG32(0xE0001004u), t0 = us_now();
        while (us_now() - t0 < 10000u) {}
        RES[R_CYC_10MS] = REG32(0xE0001004u) - c0;
        gpt_stop();
        RES[R_B04] = (gpio1_psr() >> 4) & 1u;
        RES[R_BPRESSED] = ((gpio1_psr() >> 21) & 1u) ? 0u : 1u;   /* reset mux of AD_B1_05 is GPIO */
        RES[R_PATH] = 0x50524F42u; /* PROB */
        RES[R_WHY] = (uint32_t)ik_ok | ((uint32_t)or_ok << 1);
        back_to_sdp();
    }

    uint32_t want_ik = mode == MODE_IK;
    if (mode == MODE_SELECT) {
        uint32_t mux_b = REG32(MUX_AD_B1_05), mux_led = REG32(MUX_EMC_41), pad_led = REG32(PAD_EMC_41);
        uint32_t g3 = gpio3_base();
        uint32_t dr3 = REG32(g3), gdir3 = REG32(g3 + 4u);
        REG32(MUX_AD_B1_05) = 0x15u;                             /* ALT5 GPIO1_IO21 + SION, input */
        REG32(PAD_EMC_41) = 4u << 3;
        REG32(g3) = dr3 & ~(1u << 27);
        REG32(g3 + 4u) = gdir3 | (1u << 27);
        REG32(MUX_EMC_41) = 5u;
        gpt_start();
        uint32_t t0 = us_now(), last = t0, held = 0u, n = 0u, pressed = 0u;
        uint32_t win = g_cfg.window_ms > 5000u ? 5000u : g_cfg.window_ms;
        while (us_now() - t0 < win * 1000u) {
            uint32_t now = us_now();
            uint32_t on = ((now - t0) / 62500u) & 1u;           /* 8 Hz blink: "press B now" */
            REG32(g3) = on ? (REG32(g3) | (1u << 27)) : (REG32(g3) & ~(1u << 27));
            if (now - last >= 1000u) {
                last = now;
                n++;
                if (!((gpio1_psr() >> 21) & 1u)) { held++; pressed++; } else held = 0u;
                if (held >= 50u) { want_ik = 1u; break; }       /* 50 ms continuously pressed */
            }
        }
        if (want_ik) {                                           /* light steady 300 ms: "IK chosen" */
            REG32(g3) |= 1u << 27;
            uint32_t t1 = us_now();
            while (us_now() - t1 < 300000u) {}
        }
        RES[R_BSAMPLES] = n; RES[R_BPRESSED] = pressed;
        gpt_stop();
        REG32(g3) = dr3;
        REG32(MUX_EMC_41) = mux_led;
        REG32(PAD_EMC_41) = pad_led;
        REG32(g3 + 4u) = gdir3;
        REG32(MUX_AD_B1_05) = mux_b;
    }

    if (want_ik && !ik_ok && or_ok) want_ik = 0u;
    if (!want_ik && !or_ok && ik_ok) want_ik = 1u;
    RES[R_WHY] = (uint32_t)ik_ok | ((uint32_t)or_ok << 1);
    if (want_ik && ik_ok) { RES[R_PATH] = 0x4B49u; go_ik(iksp, ikpc, pm0, vtor0); }          /* "IK" */
    if (!want_ik && or_ok) { RES[R_PATH] = 0x524Fu; go_openrig(m); }             /* "OR" */
    RES[R_PATH] = 0x50445344u; /* "SDP": neither target is usable */
    probe_enter();
    back_to_sdp();
}

/* Vector table at 0x60E00000: the ROM loads MSP and PC from here (entry = this address in IK's IVT). */
__attribute__((section(".vectors"), used))
const uint32_t g_db_vectors[2] = { 0x2027FF00u,   /* OCRAM2: fixed, whatever FlexRAM IK's DCD sets */ (uint32_t)&dualboot_entry };
