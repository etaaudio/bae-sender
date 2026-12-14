/* A ring of stereo float frames: one writer, one reader. SPDX-License-Identifier: MPL-2.0
 * The BAE driver writes what apps play (real-time IO thread); baed's sender reads it. */
#ifndef BAE_RING_H
#define BAE_RING_H

#include <stdatomic.h>
#include <stdint.h>

#define BAE_RING_FRAMES (1u << 17)   /* 2.7 s at 48 kHz, 0.68 s at 192 kHz */

typedef struct {
    _Atomic uint64_t wpos;                  /* frames written */
    uint64_t rpos;                          /* reader only */
    _Atomic int resync;
    _Atomic uint64_t silent, resyncs, level;
    float buf[BAE_RING_FRAMES * 2];
} bae_ring;

/* Writer: append frames. Never blocks; old audio is overwritten if the reader falls behind. */
void bae_ring_write(bae_ring *r, const float *interleaved, uint32_t frames);

/* Reader: `frames` frames, from a point held `lag_ms` behind the writer. Missing audio is silence;
 * a reader too far behind or ahead jumps back to the lag. Returns the frames of real audio. */
uint32_t bae_ring_read(bae_ring *r, float *interleaved, uint32_t frames, uint32_t rate, double lag_ms);

/* Reader: start again at the lag on the next read (a new stream, a new rate). */
void bae_ring_resync(bae_ring *r);

typedef struct { uint64_t silent, resyncs; double level_ms; } bae_ring_stats;
bae_ring_stats bae_ring_get_stats(bae_ring *r, uint32_t rate);

#endif
