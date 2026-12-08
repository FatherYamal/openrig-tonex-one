#ifndef TONEX_SDRAM_H
#define TONEX_SDRAM_H

#include <stddef.h>
#include <stdint.h>

/* ToneX One external SDRAM on SEMC CS0. Verified 2026-12-05: 16 MB fitted at
 * 0x80000000 (stock DCD maps a 32 MB window that mirrors). See docs/looper-design.md. */

#define SDRAM_BASE      0x80000000u
#if defined(OPENRIG_BOARD_PEDAL) && defined(OPENRIG_PEDAL_SDRAM)
#define SDRAM_SIZE      0x02000000u /* TONEX Pedal: W9825G6KH, 32 MB (sdram_pedal.c) */
#else
#define SDRAM_SIZE      0x01000000u /* 16 MB */
#endif
#define SDRAM_COLD_RESERVE 0x10000u  /* first 64 KB: .text.cold window (see link_fw.ld) */

/* Bring up SEMC + pins (stock DCD values, BR0 forced to 16 MB), run a short
 * pattern check. Returns 1 on success, 0 if the chip fails — caller must not
 * use SDRAM features when this returns 0. Safe to call once after clocks + IO. */
int sdram_init(void);

/* 1 after a successful sdram_init(), else 0. */
int sdram_ok(void);

/* Bump allocator over the SDRAM pool. Aligns to 32 bytes. Returns NULL if the
 * pool is down or the request does not fit. Not thread-safe; call from boot /
 * non-ISR setup only for now. */
void *sdram_alloc(size_t bytes);

/* Bytes still free in the bump pool (0 if !sdram_ok()). */
size_t sdram_bytes_free(void);

/* Host-triggered check used by the experimental SysEx probe. Walks `nbytes`
 * (clamped, word-aligned) at `offset` from SDRAM_BASE with a write/~write
 * march. Returns the number of word mismatches (0 = pass). Returns UINT32_MAX
 * if SDRAM is down or the range is out of bounds. Does not touch the bump
 * pointer. */
uint32_t sdram_march(uint32_t offset, uint32_t nbytes);

#if defined(OPENRIG_BOARD_PEDAL) && defined(OPENRIG_PEDAL_SDRAM)
/* TONEX Pedal (sdram_pedal.c): bring SEMC + the 32 MB part up and self-test it; 1 = up, 0 = down
 * (pads back to GPIO, record at 0x2027C880). Called by board_pedal.c's sdram_init after the cold copy. */
int pedal_sdram_up(void);
#endif

#endif /* TONEX_SDRAM_H */
