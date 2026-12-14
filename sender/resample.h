/* Stereo upsampling. SPDX-License-Identifier: MPL-2.0 */
#ifndef BAE_RESAMPLE_H
#define BAE_RESAMPLE_H

#include <stdint.h>

/* The filters BAE offers for the upsampling before the effects, and the short one for the step from
 * there up to the DSD rate. */
enum {
    BAE_RS_LINEAR,    /* 128 taps a phase: flat to 0.455 of the source rate (21.8 kHz at 48 kHz) */
    BAE_RS_LONG,      /* 512 taps a phase: flat to 0.48 of the source rate, steeper, deeper stopband */
    BAE_RS_MINIMUM,   /* LINEAR's response at minimum phase: no ringing before a transient */
    BAE_RS_DSD_STEP,  /* 16 taps a phase: from the effects' rate to 8x it, on the way to the DSD rate */
    BAE_RS_SINC,      /* 1024 taps a phase, near brick-wall: flat to 0.49 of the source rate, -150 dB by 0.5.
                       * Used for the first doubling (bae_rs_sinc_stages), where it's cheap */
    BAE_RS_SINC_REST, /* 32 taps a phase: after BAE_RS_SINC, the rest of the way up (an easy job: the audio
                       * already ends at a quarter of its input rate) */
    BAE_RS_DOWN,      /* the only kind that goes down (in > out): from the processing rate to the output's,
                       * flat to 0.455 of the OUTPUT rate, about 90 dB down by its Nyquist; 128 taps a phase
                       * times in/out, so as steep as LINEAR measured at the output */
};

/* Sinc's two stages for in -> out: the first doubles (or, below 2x, goes all the way), the second
 * takes it on to out. Sets *mid to the rate between them (== out: no second stage). */
void bae_rs_sinc_stages(uint32_t in, uint32_t out, uint32_t *mid);

typedef struct {
    uint32_t l, m, taps;   /* out/in = l/m, in lowest terms; l == m: copy */
    float *ph;             /* l branches of `taps`, newest input first */
    float *hist;           /* 2 channels x 2 * taps: each twice over, one contiguous window */
    uint32_t pos, acc;
    int shared;            /* ph belongs to the cache (bae_rs_init_fast), not to this one */
} bae_rs;

/* in -> out: out >= in, or any ratio with BAE_RS_DOWN. Allocates (minimum phase also runs an FFT): call when the rates or the
 * filter change, not per block. 0, or -1 (out of memory, or out < in without BAE_RS_DOWN: then it copies). */
int bae_rs_init(bae_rs *r, uint32_t in, uint32_t out, int kind);
void bae_rs_free(bae_rs *r);
/* For the sender's thread, which mustn't stall: the filter from the cache if it's built; a minimum-
 * phase one not built yet is built in the background, and linear phase stands in meanwhile.
 * Returns 1 if `kind` is what was set up, 0 if the stand-in (call again later), -1 on failure. */
int bae_rs_init_fast(bae_rs *r, uint32_t in, uint32_t out, int kind);
/* `frames` interleaved stereo frames in; returns the frames written, at most frames * l / m + 1. */
uint32_t bae_rs_run(bae_rs *r, const float *in, uint32_t frames, float *out);

#endif
