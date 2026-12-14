/* PCM to DSD: a 5th-order delta-sigma modulator, one channel. SPDX-License-Identifier: MPL-2.0 */
#ifndef BAE_DSD_H
#define BAE_DSD_H

#include <stdint.h>

typedef struct {
    double b[6], a[6];   /* the loop's filter on the quantisation error: (NTF - 1) = B / A */
    double z[6];         /* its state */
    uint64_t resets;     /* times the loop went unstable and was reset (should stay 0) */
} bae_sdm;

/* Noise transfer function: zeros at DC, Butterworth poles placed for an out-of-band gain of 1.5
 * (Lee's rule): stable for inputs up to about half scale. */
void bae_sdm_init(bae_sdm *m);
/* One sample in (keep it within +-0.5: SACD's 50% modulation), one bit out: 1 or 0. */
static inline int bae_sdm_bit(bae_sdm *m, double u)
{
    double g = m->z[1], v = u + g, y = v >= 0 ? 1.0 : -1.0, e = y - v;
    if (v > 8 || v < -8) { for (int i = 0; i < 6; i++) m->z[i] = 0; m->resets++; }
    else {
        for (int i = 1; i < 5; i++) m->z[i] = m->b[i] * e - m->a[i] * g + m->z[i + 1];
        m->z[5] = m->b[5] * e - m->a[5] * g;
    }
    return y > 0;
}

#endif
