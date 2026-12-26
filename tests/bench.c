/* What the upsampling filters and the DSD modulator cost, plain (tests/plain.h) and as they ship: percent of one core, both
 * channels, in 5 ms blocks. `make bench`. Processor time, the best of 7 runs. SPDX-License-Identifier: MPL-2.0 */
#include "plain.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define SECONDS 1
static float x[2 * 1600000], y[2 * 1600000];
static uint8_t left[1 << 19], right[1 << 19];

static double now(void) { struct timespec t; clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static double filter(uint32_t in, uint32_t out, int kind, int plain)
{
    bae_rs r = { 0 };
    assert(bae_rs_init(&r, in, out, kind) == 0);
    double best = 1e9;
    for (int run = 0; run < 7; run++) {
        double t = now();
        for (uint32_t b = 0; b < 200 * SECONDS; b++) (plain ? plain_rs_run : bae_rs_run)(&r, x + 2 * (b * (in / 200)), in / 200, y);
        t = now() - t;
        if (t < best) best = t;
    }
    bae_rs_free(&r);
    return 100 * best / SECONDS;
}

static double dsd(uint32_t k, int kind, int plain)   /* k bits per sample at 64 x 48 kHz */
{
    bae_sdm s[2];
    float prev[2] = { 0 };
    for (int c = 0; c < 2; c++) bae_sdm_init(&s[c], kind, 3072000.0 * k);
    double best = 1e9;
    for (int run = 0; run < 7; run++) {
        double t = now();
        for (int b = 0; b < 200 * SECONDS; b++) {
            const float *in = x + 2 * (b % 100) * 15360;
            if (plain) { plain_sdm(&s[0], 0, in, 15360, k, &prev[0], left); plain_sdm(&s[1], 1, in, 15360, k, &prev[1], right); }
            else bae_sdm_run2(s, in, 15360, k, prev, left, right);
        }
        t = now() - t;
        if (t < best) best = t;
    }
    return 100 * best / SECONDS;
}

int main(void)
{
    for (int i = 0; i < 2 * 1600000; i++) x[i] = 0.5f * (float)(rand() / (double)RAND_MAX * 2 - 1);
    static const struct { const char *name; uint32_t in, out; int kind; } f[] = {
        { "Linear", 48000, 384000, BAE_RS_LINEAR }, { "Linear", 48000, 768000, BAE_RS_LINEAR },
        { "Long linear", 48000, 768000, BAE_RS_LONG }, { "Minimum phase", 48000, 768000, BAE_RS_MINIMUM },
        { "Sinc, first stage", 48000, 96000, BAE_RS_SINC }, { "Sinc, second stage", 96000, 768000, BAE_RS_SINC_REST },
        { "Sinc in one stage", 48000, 768000, BAE_RS_SINC }, { "Step to DSD", 384000, 3072000, BAE_RS_DSD_STEP },
        { "Filter down", 768000, 384000, BAE_RS_DOWN } };
    puts("| % of one core | Rates, kHz | Plain | Now |\n|---|---|---|---|");
    for (unsigned i = 0; i < sizeof f / sizeof *f; i++)
        printf("| %s | %u to %u | %.1f | %.1f |\n", f[i].name, f[i].in / 1000, f[i].out / 1000, filter(f[i].in, f[i].out, f[i].kind, 1), filter(f[i].in, f[i].out, f[i].kind, 0));
    for (int kind = 0; kind < 2; kind++)
        for (uint32_t k = 1; k <= 16; k *= 2)
            printf("| Modulator, %s | DSD%u | %.1f | %.1f |\n", kind ? "precision" : "standard", 64 * k, dsd(k, kind, 1), dsd(k, kind, 0));
    return 0;
}
