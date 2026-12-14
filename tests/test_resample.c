/* The resampler (sender/resample.c): at each ratio a tone keeps its level and frequency, and its
 * image above the source's Nyquist is gone. SPDX-License-Identifier: MPL-2.0 */
#include "resample.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static double level(const float *x, int n, double f, double fs)
{
    double re = 0, im = 0;
    for (int i = 0; i < n; i++) { re += x[2 * i] * cos(2 * M_PI * f * i / fs); im += x[2 * i] * sin(2 * M_PI * f * i / fs); }
    return 20 * log10(2 * sqrt(re * re + im * im) / n + 1e-12);
}

static void check(uint32_t in, uint32_t out, double tone)
{
    static bae_rs r;
    assert(bae_rs_init(&r, in, out) == 0);
    int frames = (int)in / 2;   /* 0.5 s, in two calls: state carries over */
    float *x = malloc(sizeof(float) * 2 * frames), *y = malloc(sizeof(float) * 2 * ((size_t)frames * out / in + 4));
    for (int i = 0; i < frames; i++) x[2 * i] = x[2 * i + 1] = 0.5f * (float)sin(2 * M_PI * tone * i / in);
    uint32_t n = bae_rs_run(&r, x, frames / 2, y);
    n += bae_rs_run(&r, x + 2 * (frames / 2), frames - frames / 2, y + 2 * n);
    uint32_t want = (uint32_t)((uint64_t)frames * out / in);
    assert(n >= want - 1 && n <= want + 1);   /* the ratio is exact */
    int skip = (int)(out / 10), len = (int)(out / 10) * 3;   /* 0.1 s in, 0.3 s long */
    double pass = level(y + 2 * skip, len, tone, out), image = level(y + 2 * skip, len, in - tone, out);
    printf("%u -> %u: %.0f Hz at %.2f dBFS, image at %.0f Hz %.1f dBFS\n", in, out, tone, pass, in - tone, image);
    assert(fabs(pass - 20 * log10(0.5)) < 0.1);
    assert(image < -85);
    bae_rs_free(&r);
    free(x); free(y);
}

int main(void)
{
    check(48000, 192000, 1000);
    check(44100, 192000, 1000);    /* 640/147 */
    check(44100, 48000, 1000);
    check(48000, 768000, 1000);
    check(44100, 192000, 20000);   /* top of the passband */
    static bae_rs r;
    assert(bae_rs_init(&r, 96000, 48000) == -1 && r.l == r.m);   /* never down: copies */
    puts("test_resample: ok");
    return 0;
}
