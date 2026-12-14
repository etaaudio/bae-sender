/* The shared timeline (design: Technical Plan -> Timeline, Pacing).
 * SPDX-License-Identifier: MIT
 *
 * The plug-in steps laps with eta_lap_next and publishes each with
 * eta_anchor_publish. etad reads the anchor and asks eta_target_pos how far
 * the timeline has run. All math is integer (signed 128-bit intermediates),
 * so nothing drifts and nothing overflows however long a stream runs. */
#ifndef ETA_TIMELINE_H
#define ETA_TIMELINE_H

#include <stdatomic.h>
#include <stdint.h>

/* Host clock: nanoseconds = ticks * numer / denom (mach_timebase_info). */
typedef struct { uint32_t numer, denom; } eta_timebase;

/* One lap of the plug-in's ring. host/sample are the lap's start.
 * rem carries the sub-tick remainder so lap lengths sum exactly.
 * ponytail: holds rate + timebase instead of a rounded nominal_ticks, because
 * 250 ms is not a whole number of ticks and rounding once per lap is a ~0.2 ppm bias. */
typedef struct {
    uint64_t host, sample;
    uint64_t rem;
    uint32_t ring_frames, frame_rate;
    eta_timebase tb;
} eta_lap;

/* Anchor in shared memory, under a sequence counter (odd = being written). */
typedef struct {
    _Atomic uint32_t seq;
    _Atomic uint64_t sample, host;
    _Atomic int64_t  ppb;
} eta_anchor;

typedef struct { uint64_t sample, host; int64_t ppb; } eta_anchor_val;

/* Start a timeline at host time `host`, sample 0. */
void eta_lap_init(eta_lap *l, uint64_t host, uint32_t ring_frames, uint32_t frame_rate, eta_timebase tb);

/* Advance one lap at rate offset ppb (positive = faster). */
void eta_lap_next(eta_lap *l, int64_t ppb);

/* Writer: publish the lap's start and the ppb it runs at. Single writer. */
void eta_anchor_publish(eta_anchor *a, const eta_lap *l, int64_t ppb);

/* Reader: a consistent copy, retrying while a write is in progress. */
eta_anchor_val eta_anchor_read(const eta_anchor *a);

/* Timeline position at host time now. Signed: now may be before a.host. */
int64_t eta_target_pos(const eta_anchor_val *a, uint64_t now, uint32_t frame_rate, const eta_timebase *tb);

/* SPEC 8.2: packets per cycle for a stream. sample_payload = max_packet - 24. */
uint32_t eta_packets_per_cycle(uint32_t frame_rate, uint16_t bytes_per_frame, uint16_t sample_payload, uint32_t cycle_us);

/* Split `due` frames over `packets` packets of at most cap_frames each,
 * earlier packets taking the extra frame (SPEC 4.2). Returns frames placed;
 * anything above packets x cap_frames is left for the next cycle. */
uint32_t eta_split(uint32_t due, uint32_t packets, uint32_t cap_frames, uint32_t out[]);

#endif
