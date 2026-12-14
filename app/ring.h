/* The processed audio between the tap's callback and the sender. SPDX-License-Identifier: MPL-2.0
 * One writer (bae_io_proc, real-time) and one reader (the sender's cycle). Stereo interleaved float. */
#ifndef BAE_RING_H
#define BAE_RING_H

#include <stdint.h>

/* Writer: append frames. Never blocks; old audio is overwritten if the reader falls behind. */
void bae_ring_write(const float *interleaved, uint32_t frames);

/* Reader: `frames` frames, from a point held `lag_ms` behind the writer. Missing audio is silence;
 * a reader too far behind or ahead jumps back to the lag. Returns the frames of real audio. */
uint32_t bae_ring_read(float *interleaved, uint32_t frames, uint32_t rate, double lag_ms);

/* Reader: start again at the lag on the next read (a new stream, a new rate). */
void bae_ring_resync(void);

typedef struct { uint64_t silent, resyncs; double level_ms; } bae_ring_stats;
bae_ring_stats bae_ring_get_stats(uint32_t rate);

#endif
