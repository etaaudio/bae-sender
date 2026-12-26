/* The resampler (sender/resample.c): at each ratio a tone keeps its level and frequency, and its
 * image above the source's Nyquist is gone; and the sums in vectors are within rounding of the plain ones. SPDX-License-Identifier: MPL-2.0 */
#include "plain.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

/* bae_rs_run against the loop before vectors, noise at full scale, every filter. Both round; next to the same sums in double,
 * the vectors must be no further off than the plain loop was, and the two may differ by no more than both errors together.
 * `shipped`: built with the flags that ship; the sanitizers' build doesn't use vectors, so there the two are equal. And
 * not-a-number still comes through as one (the effects look for it). */
static double rms(double sum, uint32_t n) { return 10 * log10(sum / n + 1e-30); }
static void within_rounding(int shipped)
{
    static const struct { const char *name; uint32_t in, out; int kind; } f[] = {
        { "linear", 44100, 192000, BAE_RS_LINEAR }, { "linear", 48000, 768000, BAE_RS_LINEAR }, { "long", 48000, 768000, BAE_RS_LONG },
        { "minimum", 48000, 768000, BAE_RS_MINIMUM }, { "dsd step", 384000, 3072000, BAE_RS_DSD_STEP }, { "sinc", 48000, 96000, BAE_RS_SINC },
        { "sinc", 44100, 48000, BAE_RS_SINC }, { "sinc rest", 96000, 768000, BAE_RS_SINC_REST }, { "down", 768000, 48000, BAE_RS_DOWN },
        { "down", 705600, 352800, BAE_RS_DOWN } };
    enum { N = 6000 };
    static float x[2 * N], y[2 * (16 * N + 8)], z[2 * (16 * N + 8)];
    static double e[2 * (16 * N + 8)];
    for (int i = 0; i < 2 * N; i++) x[i] = (float)(rand() / (double)RAND_MAX * 2 - 1);
    for (unsigned k = 0; k < sizeof f / sizeof *f; k++) {
        bae_rs a = { 0 }, b = { 0 }, c = { 0 };
        assert(!bae_rs_init(&a, f[k].in, f[k].out, f[k].kind) && !bae_rs_init(&b, f[k].in, f[k].out, f[k].kind) && !bae_rs_init(&c, f[k].in, f[k].out, f[k].kind));
        uint32_t n = bae_rs_run(&a, x, N, y);
        assert(n == plain_rs_run(&b, x, N, z) && n == exact_rs_run(&c, x, N, e) && a.pos == b.pos && a.acc == b.acc);
        double now = 0, was = 0, apart = 0;
        for (uint32_t i = 0; i < 2 * n; i++) {
            now += (y[i] - e[i]) * (y[i] - e[i]); was += (z[i] - e[i]) * (z[i] - e[i]); apart += ((double)y[i] - z[i]) * ((double)y[i] - z[i]);
        }
        printf("%-9s %u -> %u: rounding %.0f dBFS, in the plain loop %.0f; %.0f apart\n", f[k].name, f[k].in, f[k].out, rms(now, 2 * n), rms(was, 2 * n), rms(apart, 2 * n));
        assert(now <= was && sqrt(apart) <= sqrt(now) + sqrt(was) + 1e-12);
        assert(!shipped || now < was);   /* equal: the vectors, and the speed, are gone */
        float bad[2] = { NAN, 0 };
        n = bae_rs_run(&a, bad, 1, y);
        if (n) assert(isnan(y[0]) && !isnan(y[1]));
        bae_rs_free(&a); bae_rs_free(&b); bae_rs_free(&c);
    }
}

int main(int argc, char **argv)
{
    (void)argv;
    within_rounding(argc > 1);
    if (argc > 1) return 0;   /* `test_resample shipped`: only that */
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
