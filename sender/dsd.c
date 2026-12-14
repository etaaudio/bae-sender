/* PCM to DSD: a 5th-order delta-sigma modulator, one channel. SPDX-License-Identifier: MPL-2.0
 *
 * Error-feedback form: v = u + F(e), y = sign(v), e = y - v, F = NTF - 1, so Y = U + NTF * E.
 * NTF = (1 - z^-1)^5 / D(z^-1): the quantisation noise is pushed out of the audio band, up toward
 * the DSD rate, where the DAC's analogue filter takes it. D's poles are a digital Butterworth
 * high-pass's, its corner found by bisection so the NTF's gain at Nyquist (its largest) is 1.5.
 * ponytail: zeros all at DC, no zero spreading; a 7th-order CRFB if the noise near 20 kHz at DSD64
 * ever matters. */
#include "dsd.h"
#include <complex.h>
#include <math.h>
#include <string.h>

#define ORDER 5

/* D's coefficients (a[0] = 1) for a corner at fc (cycles per sample), and the NTF's Nyquist gain. */
static double design(double fc, double a[ORDER + 1])
{
    double complex p[ORDER], d[ORDER + 1] = { 1 };
    double wc = 2 * tan(M_PI * fc);
    double complex k = 1;
    for (int i = 0; i < ORDER; i++) {
        double complex s = cexp(I * M_PI * (2 * i + ORDER + 1) / (2.0 * ORDER));   /* low-pass prototype */
        double complex hp = wc / s;                                                  /* high-pass */
        p[i] = (2 + hp) / (2 - hp);                                                   /* bilinear */
        k *= (1 + p[i]) / 2;   /* H(-1) = 1 for the normalised high-pass: its gain k = prod (1 + p) / 2^n */
    }
    for (int i = 0; i < ORDER; i++)   /* D = prod (1 - p z^-1) */
        for (int j = i + 1; j > 0; j--) d[j] -= p[i] * d[j - 1];
    for (int j = 0; j <= ORDER; j++) a[j] = creal(d[j]);
    return 1 / cabs(k);
}

void bae_sdm_init(bae_sdm *m)
{
    memset(m, 0, sizeof *m);
    double lo = 1e-4, hi = 0.45;   /* a higher corner gives a larger Nyquist gain */
    for (int it = 0; it < 60; it++) {
        double mid = (lo + hi) / 2, a[ORDER + 1];
        if (design(mid, a) > 1.5) hi = mid; else lo = mid;
    }
    design(lo, m->a);
    static const double n[ORDER + 1] = { 1, -5, 10, -10, 5, -1 };   /* (1 - z^-1)^5 */
    for (int j = 1; j <= ORDER; j++) m->b[j] = n[j] - m->a[j];
}
