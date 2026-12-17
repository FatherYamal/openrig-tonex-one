/* led_fingerprint.h: the ALT LED's colour order from real units' hardware reports (#25). */
#include "../led_fingerprint.h"
#include <stdio.h>

/* ADC counts from mV, as the report shows them (3.3 V over 12 bits). */
static uint16_t c(unsigned mv) { return (uint16_t)(mv * 4095u / 3300u); }

static int fails;

static void expect(const char *name, const unsigned mv[8], int want) {
    uint16_t v[8];
    for (int i = 0; i < 8; i++) v[i] = c(mv[i]);
    int got = led_alt_order_from(v);
    if (got != want) { printf("FAIL %s: got %d, want %d\n", name, got, want); fails++; }
}

int main(void) {
    /* BASS red, ALT red, ALT green, ALT blue: 100k then 22k, mV. */
    const unsigned as_wired[8] = { 303, 1042, 303, 1033, 305, 1041, 1651, 2690 }; /* the user's ToneX One */
    const unsigned swapped[8]  = { 306, 1045, 300, 1032, 1629, 2683, 298, 1026 }; /* PeeWee2023 (#25) */
    const unsigned both_low[8] = { 303, 1042, 303, 1033, 305, 1041, 300, 1030 };
    const unsigned both_hi[8]  = { 303, 1042, 303, 1033, 1640, 2690, 1650, 2690 };
    const unsigned half[8]     = { 303, 1042, 303, 1033, 305, 1041, 1651, 1700 }; /* 22k disagrees */
    const unsigned zeros[8]    = { 0 };                                           /* TONEX Pedal */
    expect("as wired", as_wired, 0);
    expect("green and blue swapped", swapped, 1);
    expect("no high die", both_low, -1);
    expect("two high dies", both_hi, -1);
    expect("pull-ups disagree", half, -1);
    expect("no readings", zeros, -1);
    if (!fails) printf("test_led_fingerprint: OK\n");
    return fails ? 1 : 0;
}
