/* Shared with my RAM probe programs: watchdogs, breadcrumbs, fault trap, return to the ROM loader. */
#pragma once
#include <stdint.h>

#define REG32(a) (*(volatile uint32_t *)(a))
#define REG16(a) (*(volatile uint16_t *)(a))

static void wdog_off(void) {
    if (REG16(0x400B8000u) & (1u << 2)) REG16(0x400B8000u) &= (uint16_t)~(1u << 2);
    if (REG16(0x400D0000u) & (1u << 2)) REG16(0x400D0000u) &= (uint16_t)~(1u << 2);
    if (REG32(0x400BC000u) & (1u << 7)) {           /* RTWDOG */
        REG32(0x400BC004u) = 0xD928C520u;
        REG32(0x400BC008u) = 0xFFFFu;
        REG32(0x400BC000u) = (REG32(0x400BC000u) & ~(1u << 7)) | (1u << 5);
    }
}

/* Breadcrumbs, outside the result block so a fault never loses them. */
#define CRUMB ((volatile uint32_t *)0x2022F000u)
enum { C_MAGIC, C_STAGE, C_PC, C_LR, C_CFSR, C_HFSR, C_BFAR, C_MMFAR };
#ifndef MAX_STAGE
#define MAX_STAGE 99u
#endif

/* USB1 run/stop: clearing RS drops the D+ pull-up, so the host sees the device go away. */
#define USB1_USBCMD 0x402E0140u

static void spin(uint32_t n) { for (volatile uint32_t i = 0; i < n; i++) {} }

static void usb_detach(uint32_t spins) {
    REG32(USB1_USBCMD) &= ~1u;
    spin(spins);
}

typedef struct {
    uint32_t version;
    const char *copyright;
    void (*runBootloader)(void *arg);
} rom_tree_t;

__attribute__((noreturn, used)) static void back_to_sdp(void) {
    __asm__ volatile("cpsid i" ::: "memory");
    for (uint32_t i = 0; i < 8u; i++) {
        REG32(0xE000E180u + 4u * i) = 0xFFFFFFFFu;  /* NVIC_ICER */
        REG32(0xE000E280u + 4u * i) = 0xFFFFFFFFu;  /* NVIC_ICPR */
    }
    REG32(0xE000E010u) = 0u;                        /* SysTick off */
    usb_detach(30000000u);                          /* ~100-200 ms: host must see a disconnect */
    REG32(0xE000ED08u) = 0x00200000u;               /* VTOR -> ROM */
    __asm__ volatile("dsb\nisb\ncpsie i" ::: "memory");
    const rom_tree_t *tree = *(const rom_tree_t *const *)0x0020001Cu;
    static uint32_t arg;
    arg = 0xEB110000u;                              /* tag, serial downloader, USB */
    tree->runBootloader(&arg);
    REG32(0xE000ED0Cu) = 0x05FA0004u;               /* fallback: system reset */
    for (;;) {}
}

/* Any fault: record where, then return from the exception into back_to_sdp(). */
__attribute__((used)) void fault_c(uint32_t *frame) {
    CRUMB[C_PC] = frame[6];
    CRUMB[C_LR] = frame[5];
    CRUMB[C_CFSR] = REG32(0xE000ED28u);
    CRUMB[C_HFSR] = REG32(0xE000ED2Cu);
    CRUMB[C_BFAR] = REG32(0xE000ED38u);
    CRUMB[C_MMFAR] = REG32(0xE000ED34u);
    CRUMB[C_MAGIC] = 0x31544C46u; /* FLT1 */
    frame[6] = (uint32_t)&back_to_sdp & ~1u;
    frame[7] = 0x01000000u;       /* xPSR: Thumb */
}

__attribute__((naked)) static void fault_isr(void) {
    __asm__ volatile(
        "tst lr, #4      \n"
        "ite eq          \n"
        "mrseq r0, msp   \n"
        "mrsne r0, psp   \n"
        "b fault_c       \n");
}

static uint32_t g_vtab[176] __attribute__((aligned(1024)));

#define STAGE(n) do { CRUMB[C_STAGE] = (n); if ((n) >= MAX_STAGE) back_to_sdp(); } while (0)

/* Install the fault trap and reset the breadcrumbs. Call first, with interrupts masked. */
static inline void probe_enter(void) {
    uint32_t sp;
    __asm__ volatile("mov %0, sp" : "=r"(sp));
    for (uint32_t i = 0; i < 176u; i++) g_vtab[i] = (uint32_t)&fault_isr;
    g_vtab[0] = sp;
    REG32(0xE000ED08u) = (uint32_t)g_vtab;
    __asm__ volatile("dsb\nisb" ::: "memory");
    for (uint32_t i = 0; i < 8u; i++) CRUMB[i] = 0u;
    CRUMB[C_MAGIC] = 0x31475453u; /* STG1 */
}

static inline void dwt_on(void) {
    REG32(0xE000EDFCu) |= (1u << 24);
    REG32(0xE0001FB0u) = 0xC5ACCE55u;
    REG32(0xE0001004u) = 0u;
    REG32(0xE0001000u) |= 1u;
}
