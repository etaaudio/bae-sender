/* PCM to DSD: a delta-sigma modulator. SPDX-License-Identifier: MPL-2.0
 *
 * Error-feedback form: v = u + F(e), y = sign(v), e = y - v, F = NTF - 1, so Y = U + NTF * E.
 * NTF = N(z^-1) / D(z^-1): the quantisation noise is pushed out of the audio band, up toward the
 * DSD rate, where the DAC's analogue filter takes it.
 *   N: standard puts all its zeros at DC, (1 - z^-1)^5. Precision spreads seven over 0..20 kHz at
 *      the roots of the Legendre polynomial P7 (they minimise the in-band noise power for the order).
 *   D: a digital Butterworth high-pass's poles, its corner found by bisection so the NTF's largest
 *      gain (out of band) is 1.5: the usual limit for a 1-bit loop to stay stable. */
#include "dsd.h"
#include <arm_neon.h>
#include <complex.h>
#include <math.h>
#include <string.h>

/* Roots of the Legendre polynomial P_n in (0, 1), by Newton from Chebyshev guesses. */
static int legendre_roots(int n, double out[])
{
    int k = 0;
    for (int i = 1; i <= n / 2; i++) {
        double x = cos(M_PI * (i - 0.25) / (n + 0.5));
        for (int it = 0; it < 100; it++) {
            double p0 = 1, p1 = x;
            for (int j = 2; j <= n; j++) { double p2 = ((2 * j - 1) * x * p1 - (j - 1) * p0) / j; p0 = p1; p1 = p2; }
            double dp = n * (x * p1 - p0) / (x * x - 1);
            x -= p1 / dp;
        }
        out[k++] = x;
    }
    return k;
}

static void poly_mul(double complex *p, int *len, double complex r)   /* p *= (1 - r z^-1) */
{
    p[*len] = 0;
    for (int j = *len; j > 0; j--) p[j] -= r * p[j - 1];
    (*len)++;
}

/* D for a corner at fc (cycles per sample), and the NTF's largest gain over 0..pi. */
static double design(int order, const double n[], double fc, double a[])
{
    double complex d[BAE_SDM_MAX + 1] = { 1 };
    int len = 1;
    double wc = 2 * tan(M_PI * fc);
    for (int i = 0; i < order; i++) {
        double complex s = cexp(I * M_PI * (2 * i + order + 1) / (2.0 * order));   /* low-pass prototype */
        double complex hp = wc / s;                                                  /* high-pass */
        poly_mul(d, &len, (2 + hp) / (2 - hp));                                      /* bilinear */
    }
    for (int j = 0; j <= order; j++) a[j] = creal(d[j]);
    double peak = 0;
    for (int k = 0; k <= 1024; k++) {
        double complex z1 = cexp(-I * M_PI * k / 1024), nn = 0, dd = 0, zp = 1;
        for (int j = 0; j <= order; j++) { nn += n[j] * zp; dd += a[j] * zp; zp *= z1; }
        peak = fmax(peak, cabs(nn / dd));
    }
    return peak;
}

void bae_sdm_init(bae_sdm *m, int kind, double bitrate)
{
    memset(m, 0, sizeof *m);
    int order = kind == BAE_SDM_PRECISION ? 7 : 5;
    double complex nc[BAE_SDM_MAX + 1] = { 1 };
    int len = 1;
    poly_mul(nc, &len, 1);   /* one zero at DC (an odd order's middle Legendre root is 0) */
    if (order == 5) for (int i = 1; i < 5; i++) poly_mul(nc, &len, 1);
    else {
        double r[4];
        int k = legendre_roots(7, r);
        for (int i = 0; i < k; i++) {
            double th = 2 * M_PI * r[i] * 20000.0 / bitrate;   /* the band 0..20 kHz */
            poly_mul(nc, &len, cexp(I * th));
            poly_mul(nc, &len, cexp(-I * th));
        }
    }
    double n[BAE_SDM_MAX + 1];
    for (int j = 0; j <= order; j++) n[j] = creal(nc[j]);
    double lo = 1e-4, hi = 0.45;   /* a higher corner gives a larger out-of-band gain */
    for (int it = 0; it < 60; it++) {
        double mid = (lo + hi) / 2, a[BAE_SDM_MAX + 1];
        if (design(order, n, mid, a) > 1.5) hi = mid; else lo = mid;
    }
    design(order, n, lo, m->a);
    m->order = order;
    for (int j = 1; j <= order; j++) m->b[j] = n[j] - m->a[j];
}

/* bae_sdm_bit for left and right at once, a lane each. The same operations in the same order (no `fp reassociate` here), so
 * the same bits. The state stays in registers, and `n` is a constant where this is called, so the loops unroll. */
static inline __attribute__((always_inline)) void run2(bae_sdm s[2], const int n, const float *in, uint32_t frames, uint32_t k, float prev[2], uint8_t *left, uint8_t *right)
{
    float64x2_t a[BAE_SDM_MAX + 1], b[BAE_SDM_MAX + 1], z[BAE_SDM_MAX + 2];
    for (int i = 1; i <= n; i++) {
        a[i] = (float64x2_t){ s[0].a[i], s[1].a[i] };
        b[i] = (float64x2_t){ s[0].b[i], s[1].b[i] };
        z[i] = (float64x2_t){ s[0].z[i], s[1].z[i] };
    }
    const float64x2_t one = vdupq_n_f64(1), eight = vdupq_n_f64(8);
    const float32x2_t top = vdup_n_f32(1), per = vdup_n_f32((float)k);
    float32x2_t p = vld1_f32(prev);
    uint64x2_t resets = vdupq_n_u64(0);
    for (uint32_t f = 0; f < frames; f++) {
        float32x2_t x = vld1_f32(in + 2 * f);
        x = vbsl_f32(vcgt_f32(x, top), top, vbsl_f32(vclt_f32(x, -top), -top, x));
        for (uint32_t j = 0; j < k; j++) {
            float64x2_t u = 0.5 * vcvt_f64_f32(p + (x - p) * (float)(j + 1) / per);
            float64x2_t g = z[1], v = u + g;
            uint64x2_t pos = vcgeq_f64(v, vdupq_n_f64(0)), wild = vcgtq_f64(vabsq_f64(v), eight);
            float64x2_t e = vbslq_f64(pos, one, -one) - v;
            for (int i = 1; i < n; i++) z[i] = b[i] * e - a[i] * g + z[i + 1];
            z[n] = b[n] * e - a[n] * g;
            for (int i = 1; i <= n; i++) z[i] = vreinterpretq_f64_u64(vbicq_u64(vreinterpretq_u64_f64(z[i]), wild));   /* unstable: to 0 */
            resets -= wild;
            *left++ = vgetq_lane_u64(pos, 0) & 1;
            *right++ = vgetq_lane_u64(pos, 1) & 1;
        }
        p = x;
    }
    vst1_f32(prev, p);
    for (int i = 1; i <= n; i++) { s[0].z[i] = z[i][0]; s[1].z[i] = z[i][1]; }
    s[0].resets += resets[0]; s[1].resets += resets[1];
}

void bae_sdm_run2(bae_sdm s[2], const float *in, uint32_t frames, uint32_t k, float prev[2], uint8_t *left, uint8_t *right)
{
    if (s[0].order == 7) run2(s, 7, in, frames, k, prev, left, right);
    else run2(s, 5, in, frames, k, prev, left, right);
}
