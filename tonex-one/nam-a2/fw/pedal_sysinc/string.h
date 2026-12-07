/* Minimal <string.h> for the -nostdlib Pedal build: the firmware defines these itself (main_pedal.c). */
#ifndef PEDAL_SYSINC_STRING_H
#define PEDAL_SYSINC_STRING_H
#include <stddef.h>
void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
#endif
