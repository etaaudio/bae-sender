/* PCM to DSD: a delta-sigma modulator. SPDX-License-Identifier: MPL-2.0 */
#ifndef BAE_DSD_H
#define BAE_DSD_H

#include <stdint.h>

#define BAE_SDM_MAX 7

typedef struct {
    int order;
    double b[BAE_SDM_MAX + 1], a[BAE_SDM_MAX + 1];   /* the loop's filter on the error: (NTF - 1) = B / A */
    double z[BAE_SDM_MAX + 2];                        /* its state */
    uint64_t resets;     /* times the loop went unstable and was reset */
} bae_sdm;

/* Standard: 5th order, noise nulls all at DC. Precision: 7th order, its nulls spread over
 * 0..20 kHz where they take out the most noise (the roots of the Legendre polynomial). Poles for an
 * out-of-band gain of 1.5 (Lee's rule) in both. `bitrate` places precision's nulls. */
enum { BAE_SDM_STANDARD, BAE_SDM_PRECISION };
void bae_sdm_init(bae_sdm *m, int kind, double bitrate);

/* One channel, one sample in (keep it within +-0.5: SACD's 50% modulation), one bit out: 1 or 0.
 * What bae_sdm_run2 must match bit for bit (tests/test_dsd.c). */
static inline int bae_sdm_bit(bae_sdm *m, double u)
{
    double g = m->z[1], v = u + g, y = v >= 0 ? 1.0 : -1.0, e = y - v;
    if (v > 8 || v < -8) { for (int i = 0; i <= BAE_SDM_MAX + 1; i++) m->z[i] = 0; m->resets++; }
    else {
        int n = m->order;
        for (int i = 1; i < n; i++) m->z[i] = m->b[i] * e - m->a[i] * g + m->z[i + 1];
        m->z[n] = m->b[n] * e - m->a[n] * g;
    }
    return y > 0;
}

/* Left and right side by side (both of one kind): `frames` interleaved stereo frames, each held within +-1, interpolated in a
 * straight line from the one before (prev, updated) to k bits, and modulated at 50% for full scale, as SACD does. */
void bae_sdm_run2(bae_sdm s[2], const float *in, uint32_t frames, uint32_t k, float prev[2], uint8_t *left, uint8_t *right);

#endif
