/* The processed audio between the tap's callback and the sender. SPDX-License-Identifier: MPL-2.0
 * A single-producer, single-consumer ring of stereo float frames, positions counted in frames.
 * It lives for the process, so the sender can read while the engine rebuilds the tap. */
#include "ring.h"
#include <stdatomic.h>
#include <string.h>

#define FRAMES (1u << 17)   /* 2.7 s at 48 kHz, 0.68 s at 192 kHz */
static float buf[FRAMES * 2];
static _Atomic uint64_t wpos;            /* frames written */
static uint64_t rpos;                    /* reader only */
static _Atomic int resync = 1;
static _Atomic uint64_t silent, resyncs;
static _Atomic uint64_t level;           /* frames between reader and writer, last read */

void bae_ring_write(const float *in, uint32_t frames)
{
    uint64_t w = atomic_load_explicit(&wpos, memory_order_relaxed);
    for (uint32_t done = 0; done < frames;) {
        uint32_t at = (uint32_t)((w + done) % FRAMES), n = frames - done < FRAMES - at ? frames - done : FRAMES - at;
        memcpy(buf + 2 * at, in + 2 * done, (size_t)n * 2 * sizeof(float));
        done += n;
    }
    atomic_store_explicit(&wpos, w + frames, memory_order_release);
}

void bae_ring_resync(void) { atomic_store(&resync, 1); }

uint32_t bae_ring_read(float *out, uint32_t frames, uint32_t rate, double lag_ms)
{
    uint64_t w = atomic_load_explicit(&wpos, memory_order_acquire);
    uint64_t lag = (uint64_t)(lag_ms * rate / 1000.0), slack = (uint64_t)rate / 5;   /* 200 ms either way */
    if (lag + slack > FRAMES / 2) lag = FRAMES / 4, slack = FRAMES / 4;
    if (atomic_exchange(&resync, 0) || rpos > w || w - rpos > lag + slack) {
        rpos = w > lag ? w - lag : 0;
        atomic_fetch_add(&resyncs, 1);
    }
    uint64_t have = w - rpos;
    uint32_t real = have < frames ? (uint32_t)have : frames;
    for (uint32_t done = 0; done < real;) {
        uint32_t at = (uint32_t)((rpos + done) % FRAMES), n = real - done < FRAMES - at ? real - done : FRAMES - at;
        memcpy(out + 2 * done, buf + 2 * at, (size_t)n * 2 * sizeof(float));
        done += n;
    }
    if (real < frames) {   /* the writer is behind: silence, and don't run past it */
        memset(out + 2 * real, 0, (size_t)(frames - real) * 2 * sizeof(float));
        atomic_fetch_add(&silent, frames - real);
    }
    rpos += real;
    atomic_store(&level, w - rpos);
    return real;
}

bae_ring_stats bae_ring_get_stats(uint32_t rate)
{
    return (bae_ring_stats){ atomic_load(&silent), atomic_load(&resyncs), rate ? atomic_load(&level) * 1000.0 / rate : 0 };
}
