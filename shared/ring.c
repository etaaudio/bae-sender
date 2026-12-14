/* A ring of stereo float frames: one writer, one reader. SPDX-License-Identifier: MPL-2.0
 * Positions count frames. It lives in the memory baed shares with the driver (bae_shm.h), so the
 * reader treats the writer's position as untrusted: every index is taken modulo the ring. */
#include "ring.h"
#include <string.h>

#define FRAMES BAE_RING_FRAMES

void bae_ring_write(bae_ring *r, const float *in, uint32_t frames)
{
    uint64_t w = atomic_load_explicit(&r->wpos, memory_order_relaxed);
    for (uint32_t done = 0; done < frames;) {
        uint32_t at = (uint32_t)((w + done) % FRAMES), n = frames - done < FRAMES - at ? frames - done : FRAMES - at;
        memcpy(r->buf + 2 * at, in + 2 * done, (size_t)n * 2 * sizeof(float));
        done += n;
    }
    atomic_store_explicit(&r->wpos, w + frames, memory_order_release);
}

void bae_ring_resync(bae_ring *r) { atomic_store(&r->resync, 1); }

uint32_t bae_ring_read(bae_ring *r, float *out, uint32_t frames, uint32_t rate, double lag_ms)
{
    uint64_t w = atomic_load_explicit(&r->wpos, memory_order_acquire);
    uint64_t lag = (uint64_t)(lag_ms * rate / 1000.0), slack = (uint64_t)rate / 5;   /* 200 ms either way */
    if (lag + slack > FRAMES / 2) lag = FRAMES / 4, slack = FRAMES / 4;
    if (atomic_exchange(&r->resync, 0) || r->rpos > w || w - r->rpos > lag + slack) {
        r->rpos = w > lag ? w - lag : 0;
        atomic_fetch_add(&r->resyncs, 1);
    }
    uint64_t have = w - r->rpos;
    uint32_t real = have < frames ? (uint32_t)have : frames;
    for (uint32_t done = 0; done < real;) {
        uint32_t at = (uint32_t)((r->rpos + done) % FRAMES), n = real - done < FRAMES - at ? real - done : FRAMES - at;
        memcpy(out + 2 * done, r->buf + 2 * at, (size_t)n * 2 * sizeof(float));
        done += n;
    }
    if (real < frames) {   /* the writer is behind: silence, and don't run past it */
        memset(out + 2 * real, 0, (size_t)(frames - real) * 2 * sizeof(float));
        atomic_fetch_add(&r->silent, frames - real);
    }
    r->rpos += real;
    atomic_store(&r->level, w - r->rpos);
    return real;
}

bae_ring_stats bae_ring_get_stats(bae_ring *r, uint32_t rate)
{
    return (bae_ring_stats){ atomic_load(&r->silent), atomic_load(&r->resyncs), rate ? atomic_load(&r->level) * 1000.0 / rate : 0 };
}
