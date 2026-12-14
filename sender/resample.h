/* Stereo upsampling from the rate apps play at to the rate BAE sends at. SPDX-License-Identifier: MPL-2.0 */
#ifndef BAE_RESAMPLE_H
#define BAE_RESAMPLE_H

#include <stdint.h>

#define BAE_RS_TAPS 128   /* per phase, at the input rate */

typedef struct {
    uint32_t l, m;                     /* out/in = l/m, in lowest terms; l == m: copy */
    float *ph;                         /* l branches of BAE_RS_TAPS, newest input first */
    float hist[2][2 * BAE_RS_TAPS];    /* each channel twice over: one contiguous window */
    uint32_t pos, acc;
} bae_rs;

/* in -> out, out >= in. Allocates (the filter table, up to 1.3 MB for 44.1 -> 768 kHz): call when
 * the rates change, not per block. 0, or -1 (out of memory, or out < in: then it copies). */
int bae_rs_init(bae_rs *r, uint32_t in, uint32_t out);
void bae_rs_free(bae_rs *r);
/* `frames` interleaved stereo frames in; returns the frames written to out, at most
 * frames * l / m + 1. Delay: BAE_RS_TAPS / 2 input frames (1.3 ms at 48 kHz). */
uint32_t bae_rs_run(bae_rs *r, const float *in, uint32_t frames, float *out);

#endif
