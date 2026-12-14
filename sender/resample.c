/* Stereo upsampling from the rate apps play at to the rate BAE sends at. SPDX-License-Identifier: MPL-2.0
 *
 * Rational polyphase: the ratio out/in = l/m in lowest terms (44.1 -> 192 kHz is 640/147), a
 * Kaiser-windowed sinc (beta 9, about 90 dB stopband) of BAE_RS_TAPS taps per branch, l branches.
 * Passband to 0.455 of the input rate (21.8 kHz at 48 kHz, 20.1 kHz at 44.1 kHz), stopband from 0.5:
 * the images above the source's Nyquist are gone before the effects and the DAC.
 * ponytail: one fixed linear-phase filter for every ratio; minimum-phase or longer if anyone hears it. */
#include "resample.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static uint32_t gcd(uint32_t a, uint32_t b) { while (b) { uint32_t t = a % b; a = b; b = t; } return a; }

static double bessel_i0(double x)
{
    double s = 1, t = 1;
    for (int k = 1; k < 40; k++) { t *= (x / (2 * k)) * (x / (2 * k)); s += t; }
    return s;
}

void bae_rs_free(bae_rs *r) { free(r->ph); memset(r, 0, sizeof *r); }

int bae_rs_init(bae_rs *r, uint32_t in, uint32_t out)
{
    bae_rs_free(r);
    r->l = r->m = 1;
    if (!in || out <= in) return out < in ? -1 : 0;
    uint32_t g = gcd(in, out), l = out / g, m = in / g;
    float *ph = malloc(sizeof(float) * l * BAE_RS_TAPS);
    if (!ph) return -1;
    uint32_t len = l * BAE_RS_TAPS;
    double fc = 0.4775 / l;   /* cycles per sample at l * in: the middle of 0.455..0.5 of the input rate */
    double mid = (len - 1) / 2.0, beta = 9.0, i0b = bessel_i0(beta);
    for (uint32_t i = 0; i < len; i++) {
        double t = i - mid, x = t / mid;
        double sinc = t == 0 ? 2 * fc : sin(2 * M_PI * fc * t) / (M_PI * t);
        ph[(i % l) * BAE_RS_TAPS + i / l] = (float)(sinc * bessel_i0(beta * sqrt(fmax(0, 1 - x * x))) / i0b * l);
    }
    r->ph = ph; r->l = l; r->m = m;
    return 0;
}

uint32_t bae_rs_run(bae_rs *r, const float *in, uint32_t frames, float *out)
{
    if (r->l == r->m) { memcpy(out, in, (size_t)frames * 2 * sizeof(float)); return frames; }
    const uint32_t T = BAE_RS_TAPS;
    uint32_t n = 0;
    for (uint32_t f = 0; f < frames; f++) {
        r->pos = (r->pos + T - 1) % T;   /* newest sample at pos */
        for (int c = 0; c < 2; c++) r->hist[c][r->pos] = r->hist[c][r->pos + T] = in[2 * f + c];
        const float *a = r->hist[0] + r->pos, *b = r->hist[1] + r->pos;
        for (; r->acc < r->l; r->acc += r->m) {   /* every output that falls before the next input */
            const float *h = r->ph + (size_t)r->acc * T;
            float x = 0, y = 0;
            for (uint32_t j = 0; j < T; j++) { x += h[j] * a[j]; y += h[j] * b[j]; }
            out[2 * n] = x; out[2 * n + 1] = y;
            n++;
        }
        r->acc -= r->l;
    }
    return n;
}
