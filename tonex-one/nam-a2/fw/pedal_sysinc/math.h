/* Minimal <math.h> for the -nostdlib Pedal build (Homebrew arm-none-eabi-gcc has no newlib headers).
 * nam_a2lite.c only uses fmaxf, which bench/inline_fmaxf.h maps to VMAXNM. */
#ifndef PEDAL_SYSINC_MATH_H
#define PEDAL_SYSINC_MATH_H
#endif
