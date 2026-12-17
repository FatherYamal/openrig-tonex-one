/* The ToneX One's ALT LED colour order from its fingerprint (v1.3.76, #25). Pure, so the host tests
 * run it on real units' readings (tests/test_led_fingerprint.c).
 *
 * `v` is board_led_sense's output: BASS red, ALT red, ALT green, ALT blue, each as the 12-bit ADC
 * reading with the pad's 100 kOhm pull-up, then 22 kOhm (3.3 V: about 0.8 mV per count). The blue
 * die reads far above the others, so the pin it sits on gives the order. Measured 2026-12-17, mV:
 *   as wired (order 0):          ALT green pin  305 / 1041, ALT blue pin 1651 / 2690
 *   green and blue swapped (1):  ALT green pin 1629 / 2683, ALT blue pin  298 / 1026
 * Every other sensed pin reads about 300 / 1030. The thresholds sit well inside that gap, on both
 * pull-ups. Returns 0, 1, or -1 when the reading is unclear. */
#ifndef OPENRIG_LED_FINGERPRINT_H
#define OPENRIG_LED_FINGERPRINT_H

#include <stdint.h>

#define LED_DIE_HIGH_100K 1241u /* 1.0 V */
#define LED_DIE_LOW_100K   869u /* 0.7 V */
#define LED_DIE_HIGH_22K  2482u /* 2.0 V */
#define LED_DIE_LOW_22K   1861u /* 1.5 V */

static inline int led_alt_order_from(const uint16_t v[8]) {
    const uint16_t g100 = v[4], g22 = v[5], b100 = v[6], b22 = v[7];
    const int g_high = g100 >= LED_DIE_HIGH_100K && g22 >= LED_DIE_HIGH_22K;
    const int g_low  = g100 <= LED_DIE_LOW_100K  && g22 <= LED_DIE_LOW_22K;
    const int b_high = b100 >= LED_DIE_HIGH_100K && b22 >= LED_DIE_HIGH_22K;
    const int b_low  = b100 <= LED_DIE_LOW_100K  && b22 <= LED_DIE_LOW_22K;
    if (b_high && g_low) return 0;
    if (g_high && b_low) return 1;
    return -1;
}

#endif
