/* SPDX-License-Identifier: MIT */
#include "eta_timeline.h"

typedef __int128 i128;
typedef unsigned __int128 u128;
#define E9  1000000000ll
#define E18 ((i128)E9 * E9)

/* floor(a / b) for b > 0. C division truncates toward zero. */
static i128 floordiv(i128 a, i128 b)
{
    i128 q = a / b;
    return (a % b < 0) ? q - 1 : q;
}

void eta_lap_init(eta_lap *l, uint64_t host, uint32_t ring_frames, uint32_t frame_rate, eta_timebase tb)
{
    *l = (eta_lap){ .host = host, .sample = 0, .rem = 0,
                    .ring_frames = ring_frames, .frame_rate = frame_rate, .tb = tb };
}

/* ticks = ring_frames / (rate * (1 + ppb/1e9)) seconds, in host ticks:
 *       = ring_frames * denom * 1e18 / (rate * numer * (1e9 + ppb))
 * The remainder is carried so laps sum exactly at a constant ppb. */
void eta_lap_next(eta_lap *l, int64_t ppb)
{
    u128 num = (u128)l->ring_frames * l->tb.denom * (u128)E18 + l->rem;
    u128 den = (u128)l->frame_rate * l->tb.numer * (u128)(E9 + ppb);
    l->host   += (uint64_t)(num / den);
    l->rem     = (uint64_t)(num % den);
    l->sample += l->ring_frames;
}

void eta_anchor_publish(eta_anchor *a, const eta_lap *l, int64_t ppb)
{
    uint32_t s = atomic_load_explicit(&a->seq, memory_order_relaxed);
    atomic_store_explicit(&a->seq, s + 1, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    atomic_store_explicit(&a->sample, l->sample, memory_order_relaxed);
    atomic_store_explicit(&a->host, l->host, memory_order_relaxed);
    atomic_store_explicit(&a->ppb, ppb, memory_order_relaxed);
    atomic_store_explicit(&a->seq, s + 2, memory_order_release);
}

eta_anchor_val eta_anchor_read(const eta_anchor *a)
{
    eta_anchor_val v;
    uint32_t s1, s2;
    do {
        s1 = atomic_load_explicit(&a->seq, memory_order_acquire);
        v.sample = atomic_load_explicit(&a->sample, memory_order_relaxed);
        v.host   = atomic_load_explicit(&a->host, memory_order_relaxed);
        v.ppb    = atomic_load_explicit(&a->ppb, memory_order_relaxed);
        atomic_thread_fence(memory_order_acquire);
        s2 = atomic_load_explicit(&a->seq, memory_order_relaxed);
    } while ((s1 & 1) || s1 != s2);
    return v;
}

/* frames = dt_ticks * numer/denom * 1e-9 * rate * (1e9 + ppb) * 1e-9 */
int64_t eta_target_pos(const eta_anchor_val *a, uint64_t now, uint32_t frame_rate, const eta_timebase *tb)
{
    i128 dt = (i128)(int64_t)(now - a->host);
    i128 num = dt * tb->numer * frame_rate * (E9 + a->ppb);
    return (int64_t)a->sample + (int64_t)floordiv(num, (i128)tb->denom * E18);
}

uint32_t eta_packets_per_cycle(uint32_t frame_rate, uint16_t bytes_per_frame, uint16_t sample_payload, uint32_t cycle_us)
{
    /* SPEC 8.2: max_due = ceil(rate * cycle * 1.0005) + 1 = ceil(rate * cycle_us * 10005 / 1e10) + 1 */
    uint64_t max_due = ((uint64_t)frame_rate * cycle_us * 10005 + 9999999999ull) / 10000000000ull + 1;
    return (uint32_t)((max_due * bytes_per_frame + sample_payload - 1) / sample_payload);
}

uint32_t eta_split(uint32_t due, uint32_t packets, uint32_t cap_frames, uint32_t out[])
{
    uint64_t cap = (uint64_t)packets * cap_frames;
    uint32_t n = due < cap ? due : (uint32_t)cap;
    uint32_t base = n / packets, extra = n % packets;
    for (uint32_t i = 0; i < packets; i++) out[i] = base + (i < extra);
    return n;
}
