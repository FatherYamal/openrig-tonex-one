#ifndef TONEX_CODEC_PEDAL_H
#define TONEX_CODEC_PEDAL_H
/* TONEX Pedal only (codec_pedal.c): extra state of the PCM1863 dual-gain input merge.
 * The rest of the codec API is codec.h, shared with the One's codec.c. */
#include <stdint.h>

typedef struct {
    int32_t  gain_q16;      /* G = R/L gain ratio, Q16 (default 10.5 = +20.4 dB until calibrated) */
    uint32_t cal_samples;   /* samples used by the least-squares calibration */
    uint32_t calibrated;    /* 1 = G comes from the calibration, 0 = default */
    uint32_t switches;      /* times the look-ahead switched the output to L*G */
    uint32_t l_frames;      /* frames with any L weight */
} codec_dualgain_t;

const codec_dualgain_t *codec_pedal_dualgain(void);
/* Forget G and calibrate again (e.g. after a different guitar is plugged in). */
void codec_pedal_recalibrate(void);

#endif /* TONEX_CODEC_PEDAL_H */
