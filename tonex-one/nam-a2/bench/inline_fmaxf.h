/* Force-included into nam_a2lite.c (-include): fmaxf as one VMAXNM.F32 instead of a libm call
 * (the firmware links with -nostdlib). */
#ifndef INLINE_FMAXF_H
#define INLINE_FMAXF_H
static inline float openrig_fmaxf(float a, float b) {
    float r;
    __asm__("vmaxnm.f32 %0, %1, %2" : "=t"(r) : "t"(a), "t"(b));
    return r;
}
#define fmaxf openrig_fmaxf
#endif
