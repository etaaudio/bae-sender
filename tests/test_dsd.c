/* The modulators (sender/dsd.c): a -6 dBFS tone comes out at its level, the audio band stays clean
 * (precision cleaner than standard near 20 kHz), and neither loop goes unstable, even at full
 * scale; and left and right side by side give the very bits each gives alone. SPDX-License-Identifier: MPL-2.0 */
#include "plain.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static double bin(double re, double im, long n) { return 20 * log10(2 * hypot(re, im) / n / 0.5); }   /* 50% = 0 dBFS */

/* tone level, noise at 7 and 19 kHz in a 1 Hz bin */
static void run(int kind, double bitrate, const char *name, double out[3])
{
    bae_sdm m;
    bae_sdm_init(&m, kind, bitrate);
    long n = (long)bitrate;   /* 1 s: whole cycles, no leakage */
    double s[3][2] = { { 0 } }, f[3] = { 1000, 7000, 19000 };
    for (long i = 0; i < n; i++) {
        double t = (double)i / bitrate;
        double y = bae_sdm_bit(&m, 0.5 * 0.5 * sin(2 * M_PI * 1000 * t)) ? 1 : -1;
        for (int k = 0; k < 3; k++) { s[k][0] += y * cos(2 * M_PI * f[k] * t); s[k][1] += y * sin(2 * M_PI * f[k] * t); }
    }
    for (int k = 0; k < 3; k++) out[k] = bin(s[k][0], s[k][1], n);
    printf("%-18s 1 kHz %.2f dBFS; noise per Hz: %.0f dB at 7 kHz, %.0f dB at 19 kHz; resets %llu\n",
           name, out[0], out[1], out[2], (unsigned long long)m.resets);
    assert(fabs(out[0] + 6.02) < 0.1);
    assert(m.resets == 0);
}

/* bae_sdm_run2 against bae_sdm_bit: every bit, the state and the resets, in calls of uneven length. Left and right differ:
 * music-like, far too loud, silence, and a loop pushed over so only one side resets. */
static void side_by_side(void)
{
    enum { N = 40000 };
    static float in[2 * N];
    static uint8_t l[16 * N], r[16 * N], pl[16 * N], pr[16 * N];
    uint64_t resets = 0;
    for (int kind = 0; kind < 2; kind++)
        for (uint32_t k = 1; k <= 16; k *= 2) {
            for (int i = 0; i < N; i++) {
                double noise = rand() / (double)RAND_MAX * 2 - 1;
                in[2 * i] = (float)(0.7 * sin(i * 0.002) + 0.3 * noise);
                in[2 * i + 1] = i < N / 4 ? 0 : i < N / 2 ? (float)(3 * noise) : (float)sin(i * 0.0007);
            }
            bae_sdm a[2], b[2];
            float pa[2] = { 0 }, pb[2] = { 0 };
            for (int c = 0; c < 2; c++) { bae_sdm_init(&a[c], kind, 2822400.0 * k); b[c] = a[c]; }
            for (uint32_t at = 0, n = 1; at < N; at += n, n = n * 3 % 1021 + 1) {
                if (n > N - at) n = N - at;
                if (at > N / 2) a[1].z[1] = b[1].z[1] = 9;   /* over the edge */
                bae_sdm_run2(a, in + 2 * at, n, k, pa, l + at * k, r + at * k);
                plain_sdm(&b[0], 0, in + 2 * at, n, k, &pb[0], pl + at * k);
                plain_sdm(&b[1], 1, in + 2 * at, n, k, &pb[1], pr + at * k);
                assert(!memcmp(a, b, sizeof a) && !memcmp(pa, pb, sizeof pa));
            }
            assert(!memcmp(l, pl, (size_t)N * k) && !memcmp(r, pr, (size_t)N * k));
            assert(!a[0].resets);
            resets += a[1].resets;
        }
    assert(resets);
    printf("side by side: the same bits, state and resets (%llu) as one channel at a time\n", (unsigned long long)resets);
}

int main(void)
{
    side_by_side();
    double s64[3], p64[3], s256[3], p256[3];
    run(BAE_SDM_STANDARD, 64 * 44100.0, "DSD64 standard", s64);
    run(BAE_SDM_PRECISION, 64 * 44100.0, "DSD64 precision", p64);
    run(BAE_SDM_STANDARD, 256 * 44100.0, "DSD256 standard", s256);
    run(BAE_SDM_PRECISION, 256 * 44100.0, "DSD256 precision", p256);
    assert(s64[1] < -130 && s64[2] < -110 && s256[1] < -160);
    assert(p64[2] < s64[2] - 10);   /* precision: lower noise near 20 kHz */
    for (int kind = 0; kind < 2; kind++) {   /* full 50% modulation stays stable */
        bae_sdm m;
        bae_sdm_init(&m, kind, 64 * 44100.0);
        for (long i = 0; i < 2822400; i++) bae_sdm_bit(&m, 0.5 * sin(2 * M_PI * 997 * i / 2822400.0));
        printf("full scale, %s: resets %llu\n", kind ? "precision" : "standard", (unsigned long long)m.resets);
        assert(m.resets == 0);
    }
    puts("test_dsd: ok");
    return 0;
}
