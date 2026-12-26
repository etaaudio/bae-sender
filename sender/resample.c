/* Stereo upsampling. SPDX-License-Identifier: MPL-2.0
 *
 * Rational polyphase: the ratio out/in = l/m in lowest terms (44.1 -> 192 kHz is 640/147), a
 * Kaiser-windowed sinc of `taps` taps per branch, l branches. The stopband starts at 0.5 of the input
 * rate, so the images above the source's Nyquist are gone before the effects and the DAC.
 * Minimum phase: the same magnitude response, its phase made minimum by the real cepstrum (log
 * magnitude -> fold the cepstrum onto positive times -> exp), so all its ringing comes after a
 * transient instead of half of it before. */
#include "resample.h"
#include <complex.h>
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdbool.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static uint32_t gcd(uint32_t a, uint32_t b) { while (b) { uint32_t t = a % b; a = b; b = t; } return a; }

static double bessel_i0(double x)
{
    double s = 1, t = 1;
    for (int k = 1; k < 60; k++) { t *= (x / (2 * k)) * (x / (2 * k)); s += t; }
    return s;
}

/* In-place radix-2 FFT; inverse without the 1/n. */
static void fft(double complex *x, size_t n, int inverse)
{
    for (size_t i = 1, j = 0; i < n; i++) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) { double complex t = x[i]; x[i] = x[j]; x[j] = t; }
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        double complex w = cexp((inverse ? 2 : -2) * I * M_PI / (double)len);
        for (size_t i = 0; i < n; i += len) {
            double complex wk = 1;
            for (size_t k = 0; k < len / 2; k++) {
                double complex a = x[i + k], b = x[i + k + len / 2] * wk;
                x[i + k] = a + b; x[i + k + len / 2] = a - b;
                wk *= w;
            }
        }
    }
}

/* h (len taps, linear phase) -> its minimum-phase version, in place. */
static int minimum_phase(double *h, size_t len)
{
    size_t n = 1;
    while (n < 4 * len) n <<= 1;   /* room against cepstral aliasing */
    double complex *x = calloc(n, sizeof *x);
    if (!x) return -1;
    for (size_t i = 0; i < len; i++) x[i] = h[i];
    fft(x, n, 0);
    for (size_t i = 0; i < n; i++) x[i] = log(fmax(cabs(x[i]), 1e-12));   /* floor: -240 dB */
    fft(x, n, 1);
    for (size_t i = 0; i < n; i++) x[i] /= (double)n;
    for (size_t i = 1; i < n / 2; i++) { x[i] *= 2; x[n - i] = 0; }      /* fold onto positive times */
    fft(x, n, 0);
    for (size_t i = 0; i < n; i++) x[i] = cexp(x[i]);
    fft(x, n, 1);
    for (size_t i = 0; i < len; i++) h[i] = creal(x[i]) / (double)n;
    free(x);
    return 0;
}

void bae_rs_free(bae_rs *r) { if (!r->shared) free(r->ph); free(r->hist); memset(r, 0, sizeof *r); }

int bae_rs_init(bae_rs *r, uint32_t in, uint32_t out, int kind)
{
    bae_rs_free(r);
    r->l = r->m = 1;
    bool down = kind == BAE_RS_DOWN && out < in;
    if (!in || out == in || (out < in && !down)) return out < in ? -1 : 0;
    /* taps a phase; passband and stopband edges, as fractions of the lower of the two rates; Kaiser beta */
    uint32_t taps = 128;
    double pass = 0.455, stop = 0.5, beta = 9.0;
    if (kind == BAE_RS_LONG) taps = 512, pass = 0.48, beta = 12.0;
    if (kind == BAE_RS_DSD_STEP) taps = 16, pass = 0.30, beta = 7.0;
    if (kind == BAE_RS_SINC) taps = 1024, pass = 0.49, beta = 14.0;
    if (kind == BAE_RS_SINC_REST) taps = 32, pass = 0.25, stop = 0.75, beta = 9.0;
    double below = 1;   /* down: the filter's edges sit at the output's rate, in/out times longer to stay as steep */
    if (down) { below = (double)out / in; taps = (uint32_t)(128 * ceil((double)in / out)); }
    uint32_t g = gcd(in, out), l = out / g, m = in / g, len = l * taps;
    double *h = malloc(sizeof(double) * len);
    float *ph = malloc(sizeof(float) * len), *hist = calloc(4 * taps, sizeof(float));
    if (!h || !ph || !hist) { free(h); free(ph); free(hist); return -1; }
    double fc = (pass + stop) / 2 * below / l;   /* cycles per sample at l * in: the middle of the transition band */
    double mid = (len - 1) / 2.0, i0b = bessel_i0(beta);
    for (uint32_t i = 0; i < len; i++) {
        double t = i - mid, x = t / mid;
        double sinc = t == 0 ? 2 * fc : sin(2 * M_PI * fc * t) / (M_PI * t);
        h[i] = sinc * bessel_i0(beta * sqrt(fmax(0, 1 - x * x))) / i0b * l;
    }
    if (kind == BAE_RS_MINIMUM && minimum_phase(h, len)) { free(h); free(ph); free(hist); return -1; }
    for (uint32_t i = 0; i < len; i++) ph[(i % l) * taps + i / l] = (float)h[i];
    free(h);
    r->ph = ph; r->hist = hist; r->taps = taps; r->l = l; r->m = m;
    return 0;
}

void bae_rs_sinc_stages(uint32_t in, uint32_t out, uint32_t *mid) { *mid = out >= 2 * in ? 2 * in : out; }

/* Built minimum-phase filters, by rates. ponytail: never freed; a few rate pairs in practice, at
 * most 2.6 MB each; past 16 of them, minimum phase isn't offered (linear stands in). */
static struct { uint32_t in, out; float *ph; uint32_t taps, l, m; } cache[16];
static int ncache;
static uint32_t building_in, building_out;
static pthread_mutex_t cache_mu = PTHREAD_MUTEX_INITIALIZER;

int bae_rs_init_fast(bae_rs *r, uint32_t in, uint32_t out, int kind)
{
    if (kind != BAE_RS_MINIMUM || out <= in) return bae_rs_init(r, in, out, kind) == 0 ? 1 : -1;
    pthread_mutex_lock(&cache_mu);
    for (int i = 0; i < ncache; i++)
        if (cache[i].in == in && cache[i].out == out) {
            float *hist = calloc(4 * cache[i].taps, sizeof(float));
            if (!hist) { pthread_mutex_unlock(&cache_mu); return -1; }
            bae_rs_free(r);
            *r = (bae_rs){ cache[i].l, cache[i].m, cache[i].taps, cache[i].ph, hist, 0, 0, 1 };
            pthread_mutex_unlock(&cache_mu);
            return 1;
        }
    bool start = ncache < 16 && !(building_in == in && building_out == out);
    if (start) { building_in = in; building_out = out; }
    pthread_mutex_unlock(&cache_mu);
    if (start)
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
            bae_rs t = { 0 };
            if (bae_rs_init(&t, in, out, BAE_RS_MINIMUM) == 0) {
                pthread_mutex_lock(&cache_mu);
                cache[ncache].in = in; cache[ncache].out = out; cache[ncache].ph = t.ph;
                cache[ncache].taps = t.taps; cache[ncache].l = t.l; cache[ncache].m = t.m;
                ncache++;
                building_in = building_out = 0;
                pthread_mutex_unlock(&cache_mu);
                free(t.hist);
            }
        });
    uint32_t g = gcd(in, out);
    if (r->ph && !r->shared && r->taps == 128 && r->l == out / g && r->m == in / g) return 0;   /* the stand-in is running: keep it */
    return bae_rs_init(r, in, out, BAE_RS_LINEAR) == 0 ? 0 : -1;
}

uint32_t bae_rs_run(bae_rs *r, const float *in, uint32_t frames, float *out)
{
    if (r->l == r->m) { memcpy(out, in, (size_t)frames * 2 * sizeof(float)); return frames; }
    const uint32_t T = r->taps;
    float *hl = r->hist, *hr = r->hist + 2 * T;
    uint32_t n = 0;
    for (uint32_t f = 0; f < frames; f++) {
        r->pos = (r->pos + T - 1) % T;   /* newest sample at pos */
        hl[r->pos] = hl[r->pos + T] = in[2 * f];
        hr[r->pos] = hr[r->pos + T] = in[2 * f + 1];
        const float *a = hl + r->pos, *b = hr + r->pos;
        for (; r->acc < r->l; r->acc += r->m) {   /* every output that falls before the next input */
            /* the sums may be added in any order, so in vectors: up to 10 times faster (make bench); rounds less than one by one (tests/test_resample.c) */
            #pragma clang fp reassociate(on)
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
