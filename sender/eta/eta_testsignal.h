/* Test signal for bit-perfect checks (design item 13, CUJ "Verify").
 * SPDX-License-Identifier: MIT
 *
 * A stream is ETA_TS_PREAMBLE preamble frames, then signal frames start,
 * start+1, ... Each signal sample is hash(seed, index, channel) cut to the
 * source depth `bits` and left-aligned, so the same stream padded into a wider
 * container (16-bit source sent as S32_LE) checks clean against `bits`.
 *
 * Preamble frame k (0..1023), top 16 bits of each sample, low bits zero:
 *   L = 0x5746 ^ k
 *   R = payload word k % 16: seed (w0-3), start (w4-7), bits (w8), 0 (w9-14), checksum (w15)
 * Every 16 consecutive preamble frames carry the whole payload, so sync locks
 * even if the start of the stream was lost.
 *
 * PCM, and native DSD (DSD_U32_BE/LE): each DSD word carries a 32-bit signal sample.
 * That isn't music, it only checks every bit arrives. ponytail: a DoP variant with DoP sending. */
#ifndef ETA_TESTSIGNAL_H
#define ETA_TESTSIGNAL_H

#include <stdint.h>
#include "eta_proto.h"

#define ETA_TS_PREAMBLE 1024

typedef struct {
    uint64_t seed;
    uint64_t start;   /* signal index of the first frame after the preamble */
    uint8_t  bits;    /* source depth: 16, 24 or 32, at most the container's */
} eta_ts;

typedef struct {
    uint64_t index;   /* signal index of the frame */
    uint32_t channel;
    uint8_t  expected[4], got[4];
} eta_mismatch;

typedef struct { uint16_t w[16]; uint16_t have; } eta_ts_sync_state;   /* zero to start */

/* Write stream frames pos .. pos+frames-1 (pos 0 is the first preamble frame).
 * Returns 0, or -ETA_EFORMAT for a non-PCM format or bits wider than the container. */
int eta_ts_fill(const eta_ts *t, eta_format f, uint64_t pos, uint32_t frames, uint8_t *buf);

/* Feed received frames in order, any chunk size. Once 16 preamble frames with a
 * valid checksum are seen, fills *out and returns the offset from the start of
 * this buffer where signal index out->start begins (may be >= frames: skip into
 * later buffers). Returns -1 while not locked. */
int64_t eta_ts_sync(eta_ts_sync_state *s, eta_format f, const uint8_t *buf, uint32_t frames, eta_ts *out);

/* Check `frames` signal frames starting at signal index `index`, byte-exact
 * including padding. Returns the number of mismatched samples; the first one
 * goes in *first (if not NULL). */
uint32_t eta_ts_check(const eta_ts *t, eta_format f, uint64_t index, const uint8_t *buf, uint32_t frames,
                      eta_mismatch *first);

#endif
