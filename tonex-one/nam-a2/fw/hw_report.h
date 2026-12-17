#ifndef OPENRIG_HW_REPORT_H
#define OPENRIG_HW_REPORT_H

/* Read-only hardware report (v1.3.74-pedal.8): what software can see of the board, so reports from
 * different units show whether there are board revisions (e.g. the ToneX One's ALT LED colours,
 * #25). Reading it changes nothing: fuse shadow registers, boot pins, GPIO levels and which I2C
 * addresses answer.
 *
 * The report is a list of 32-bit words, in this order (HW_REPORT_LAYOUT_V1):
 *   [0]      layout version (1)
 *   [1]      DIGPROG       silicon revision
 *   [2..3]   SRC SBMR1, SBMR2   boot configuration
 *   [4..19]  OCOTP shadows 0x400..0x4F0: LOCK, CFG0..6, MEM0..4, ANA0..2
 *   [20..28] OCOTP shadows MAC0, MAC1, GP3, GP1, GP2, SW_GP1, MISC_CONF0, MISC_CONF1, SRK_REVOKE
 *   [29..33] GPIO1..5 PSR  pad levels
 *   [34..38] GPIO1..5 GDIR directions
 *   [39..42] I2C addresses that acknowledged, bit n of word n/32 = address n (TONEX Pedal: its
 *            two buses, LPI2C2 and LPI2C3, in one map)
 *   [43..46] LED fingerprint (board_led_sense), one word per pin: BASS red, ALT red, ALT green,
 *            ALT blue; low half = ADC reading with the 100 kOhm pull-up, high half = 22 kOhm.
 *            On the ToneX One these pins are also ADC inputs, so the reading is the LED's forward
 *            voltage at a few uA (about 0.8 mV per count), which differs between LED dies and parts.
 *   [47]     (v1.3.76) the ALT colour order the boot read from that fingerprint: 0 as wired, 1 green
 *            and blue swapped, 0x7F unclear, 0xFF not read. An order the user saved replaces it.
 * Never read: the OTPMK and SW_GP2 keys, the SJC response and the SRK hashes. */

#include <stdint.h>

#define HW_REPORT_LAYOUT_V1 1u
#define HW_REPORT_WORDS     48

/* Fills `w` (HW_REPORT_WORDS words). Returns the number of words written. */
int hw_report_words(uint32_t w[HW_REPORT_WORDS]);

#endif
