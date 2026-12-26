/* The two inner loops as they were before vectors, one number at a time: what the fast ones are checked (test_resample.c,
 * test_dsd.c) and timed (bench.c) against. SPDX-License-Identifier: MPL-2.0 */
#include "dsd.h"
#include "resample.h"
#include <stddef.h>

/* bae_rs_run, its sums in order: in float as it was, and in double, next to which float's rounding shows */
#define PLAIN_RS_RUN(name, real) \
static inline uint32_t name(bae_rs *r, const float *in, uint32_t frames, real *out) \
{ \
    const uint32_t T = r->taps; \
    float *hl = r->hist, *hr = r->hist + 2 * T; \
    uint32_t n = 0; \
    for (uint32_t f = 0; f < frames; f++) { \
        r->pos = (r->pos + T - 1) % T; \
        hl[r->pos] = hl[r->pos + T] = in[2 * f]; \
        hr[r->pos] = hr[r->pos + T] = in[2 * f + 1]; \
        const float *a = hl + r->pos, *b = hr + r->pos; \
        for (; r->acc < r->l; r->acc += r->m) { \
            const float *h = r->ph + (size_t)r->acc * T; \
            real x = 0, y = 0; \
            for (uint32_t j = 0; j < T; j++) { x += (real)h[j] * a[j]; y += (real)h[j] * b[j]; } \
            out[2 * n] = x; out[2 * n + 1] = y; \
            n++; \
        } \
        r->acc -= r->l; \
    } \
    return n; \
}
PLAIN_RS_RUN(plain_rs_run, float)
PLAIN_RS_RUN(exact_rs_run, double)

/* bae_sdm_run2, one channel (ch) of it */
static inline void plain_sdm(bae_sdm *s, int ch, const float *in, uint32_t frames, uint32_t k, float *prev, uint8_t *out)
{
    for (uint32_t i = 0; i < frames; i++) {
        float x = in[2 * i + ch];
        x = x > 1 ? 1 : x < -1 ? -1 : x;
        for (uint32_t j = 0; j < k; j++)
            *out++ = (uint8_t)bae_sdm_bit(s, 0.5 * (*prev + (x - *prev) * (float)(j + 1) / (float)k));
        *prev = x;
    }
}
