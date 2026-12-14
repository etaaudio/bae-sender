/* The resampler (sender/resample.c): at each ratio a tone keeps its level and frequency, and its
 * image above the source's Nyquist is gone. SPDX-License-Identifier: MPL-2.0 */
#include "resample.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static double level(const float *x, int n, double f, double fs)
{
    double re = 0, im = 0;
    for (int i = 0; i < n; i++) { re += x[2 * i] * cos(2 * M_PI * f * i / fs); im += x[2 * i] * sin(2 * M_PI * f * i / fs); }
    return 20 * log10(2 * sqrt(re * re + im * im) / n + 1e-12);
}

static void check(uint32_t in, uint32_t out, double tone, int kind, double image_max)
{
    static bae_rs r;
    assert(bae_rs_init(&r, in, out, kind) == 0);
    int frames = (int)in / 2;   /* 0.5 s, in two calls: state carries over */
    float *x = malloc(sizeof(float) * 2 * frames), *y = malloc(sizeof(float) * 2 * ((size_t)frames * out / in + 4));
    for (int i = 0; i < frames; i++) x[2 * i] = x[2 * i + 1] = 0.5f * (float)sin(2 * M_PI * tone * i / in);
    uint32_t n = bae_rs_run(&r, x, frames / 2, y);
    n += bae_rs_run(&r, x + 2 * (frames / 2), frames - frames / 2, y + 2 * n);
    uint32_t want = (uint32_t)((uint64_t)frames * out / in);
    assert(n >= want - 1 && n <= want + 1);   /* the ratio is exact */
    int skip = (int)(out / 10), len = (int)(out / 10) * 3;   /* 0.1 s in, 0.3 s long */
    double pass = level(y + 2 * skip, len, tone, out), image = level(y + 2 * skip, len, in - tone, out);
    static const char *names[] = { "linear", "long", "minimum", "dsd step" };
    printf("%-8s %u -> %u: %.0f Hz at %.2f dBFS, image at %.0f Hz %.1f dBFS\n", names[kind], in, out, tone, pass, in - tone, image);
    assert(fabs(pass - 20 * log10(0.5)) < 0.1);
    assert(image < image_max);
    bae_rs_free(&r);
    free(x); free(y);
}

int main(void)
{
    check(48000, 192000, 1000, BAE_RS_LINEAR, -85);
    check(44100, 192000, 1000, BAE_RS_LINEAR, -85);    /* 640/147 */
    check(44100, 48000, 1000, BAE_RS_LINEAR, -85);
    check(48000, 768000, 1000, BAE_RS_LINEAR, -85);
    check(44100, 192000, 20000, BAE_RS_LINEAR, -85);   /* top of the passband */
    check(44100, 192000, 1000, BAE_RS_LONG, -110);
    check(44100, 192000, 20000, BAE_RS_LONG, -100);
    check(44100, 192000, 1000, BAE_RS_MINIMUM, -85);
    check(44100, 192000, 20000, BAE_RS_MINIMUM, -85);
    check(352800, 2822400, 1000, BAE_RS_DSD_STEP, -60);
    static bae_rs r;
    assert(bae_rs_init(&r, 96000, 48000, BAE_RS_LINEAR) == -1 && r.l == r.m);   /* never down: copies */

    /* down, only with BAE_RS_DOWN: a tone keeps its level; one above the output's Nyquist is gone
     * (it would fold to out - f) */
    struct { uint32_t in, out; double tone, high; } dn[] = { { 705600, 352800, 1000, 250000 }, { 768000, 48000, 1000, 30000 }, { 1411200, 352800, 20000, 300000 } };
    for (int k = 0; k < 3; k++) {
        static bae_rs d;
        assert(bae_rs_init(&d, dn[k].in, dn[k].out, BAE_RS_DOWN) == 0);
        int frames = (int)dn[k].in / 4;
        float *x = malloc(sizeof(float) * 2 * frames), *y = malloc(sizeof(float) * 2 * (frames + 8));
        for (int pass = 0; pass < 2; pass++) {
            double f = pass ? dn[k].high : dn[k].tone;
            for (int i = 0; i < frames; i++) x[2 * i] = x[2 * i + 1] = 0.5f * (float)sin(2 * M_PI * f * i / dn[k].in);
            bae_rs_free(&d); assert(bae_rs_init(&d, dn[k].in, dn[k].out, BAE_RS_DOWN) == 0);
            uint32_t n = bae_rs_run(&d, x, frames, y);
            assert(n >= (uint32_t)((uint64_t)frames * dn[k].out / dn[k].in) - 1);
            int skip = (int)dn[k].out / 50, len = (int)dn[k].out / 10;
            double at = pass ? dn[k].out - f : f, lv = level(y + 2 * skip, len, at, dn[k].out);
            printf("down     %u -> %u: %.0f Hz %s %.2f dBFS\n", dn[k].in, dn[k].out, f, pass ? "folds to" : "at", lv);
            if (pass) assert(lv < -85); else assert(fabs(lv - 20 * log10(0.5)) < 0.1);
        }
        bae_rs_free(&d); free(x); free(y);
    }

    /* Sinc: the long first doubling, then the short rest; 21 kHz from 44.1 kHz stays flat, its image
     * at 23.1 kHz is gone */
    for (int t = 0; t < 2; t++) {
        uint32_t in = 44100, out = 352800, mid, tone = t ? 21000 : 1000;
        bae_rs_sinc_stages(in, out, &mid);
        assert(mid == 88200);
        static bae_rs a, b;
        assert(bae_rs_init(&a, in, mid, BAE_RS_SINC) == 0 && bae_rs_init(&b, mid, out, BAE_RS_SINC_REST) == 0);
        int frames = 44100;
        float *x = malloc(sizeof(float) * 2 * frames), *y = malloc(sizeof(float) * 2 * frames * 2 + 64), *z = malloc(sizeof(float) * 2 * frames * 8 + 64);
        for (int i = 0; i < frames; i++) x[2 * i] = x[2 * i + 1] = 0.5f * (float)sin(2 * M_PI * tone * i / in);
        uint32_t n = bae_rs_run(&a, x, frames, y), n2 = bae_rs_run(&b, y, n, z);
        assert(n2 >= 352799 && n2 <= 352801);
        double pass = level(z + 2 * 35280, 35280 * 6, tone, out), image = level(z + 2 * 35280, 35280 * 6, in - tone, out);
        printf("sinc     44100 -> 352800: %u Hz at %.2f dBFS, image at %u Hz %.1f dBFS\n", tone, pass, in - tone, image);
        assert(fabs(pass - 20 * log10(0.5)) < 0.1 && image < (t ? -100 : -130));
        bae_rs_free(&a); bae_rs_free(&b);
        free(x); free(y); free(z);
    }

    /* minimum phase: the impulse response's peak comes early, no ringing before it; linear: in the middle */
    double pre_linear = 0;
    for (int kind = BAE_RS_LINEAR; kind <= BAE_RS_MINIMUM; kind += 2) {
        assert(bae_rs_init(&r, 48000, 192000, kind) == 0);
        static float x[2 * 400], y[2 * 1700];
        x[0] = x[1] = 1;
        uint32_t n = bae_rs_run(&r, x, 400, y), peak = 0;
        for (uint32_t i = 0; i < n; i++) if (fabsf(y[2 * i]) > fabsf(y[2 * peak])) peak = i;
        double pre = 0;
        for (uint32_t i = 0; i + 4 < peak; i++) pre += (double)y[2 * i] * y[2 * i];
        printf("%s phase: peak at %u of %u, energy before it %.1e\n", kind ? "minimum" : "linear", peak, 512u, pre);
        if (kind == BAE_RS_MINIMUM) assert(peak < 40 && pre < pre_linear / 2);   /* its attack, not ringing */
        else { assert(peak > 200); pre_linear = pre; }
        bae_rs_free(&r);
    }
    /* the sender's way in: linear stands in, the minimum-phase one arrives from the background */
    static bae_rs f;
    assert(bae_rs_init_fast(&f, 44100, 96000, BAE_RS_MINIMUM) == 0 && f.taps == 128 && !f.shared);
    float *keep = f.ph;
    int got = 0;
    for (int i = 0; i < 400 && !got; i++) { got = bae_rs_init_fast(&f, 44100, 96000, BAE_RS_MINIMUM) == 1; if (!got) { assert(f.ph == keep); usleep(10000); } }
    assert(got && f.shared);
    bae_rs_free(&f);
    puts("test_resample: ok");
    return 0;
}
