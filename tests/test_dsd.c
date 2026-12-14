/* The modulator (sender/dsd.c): a -6 dBFS tone comes out at its level, the audio band stays clean
 * (the noise is shaped above it), and the loop never goes unstable. SPDX-License-Identifier: MPL-2.0 */
#include "dsd.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

static void check(double bitrate, const char *name)
{
    bae_sdm m;
    bae_sdm_init(&m);
    long n = (long)bitrate;   /* 1 s: whole cycles of 1 kHz and 7 kHz, so no leakage */
    double s1r = 0, s1i = 0, s7r = 0, s7i = 0, s19r = 0, s19i = 0;
    for (long i = 0; i < n; i++) {
        double t = (double)i / bitrate;
        double y = bae_sdm_bit(&m, 0.5 * 0.5 * sin(2 * M_PI * 1000 * t)) ? 1 : -1;   /* -6 dBFS at 50% modulation */
        s1r += y * cos(2 * M_PI * 1000 * t); s1i += y * sin(2 * M_PI * 1000 * t);
        s7r += y * cos(2 * M_PI * 7000 * t); s7i += y * sin(2 * M_PI * 7000 * t);
        s19r += y * cos(2 * M_PI * 19000 * t); s19i += y * sin(2 * M_PI * 19000 * t);
    }
    double tone = 20 * log10(2 * hypot(s1r, s1i) / n / 0.5);   /* relative to 50% = 0 dBFS */
    double n7 = 20 * log10(2 * hypot(s7r, s7i) / n / 0.5), n19 = 20 * log10(2 * hypot(s19r, s19i) / n / 0.5);
    printf("%s: 1 kHz at %.2f dBFS; noise in a 1 Hz bin: %.0f dB at 7 kHz, %.0f dB at 19 kHz; resets %llu\n",
           name, tone, n7, n19, (unsigned long long)m.resets);
    assert(fabs(tone + 6.02) < 0.1);
    assert(n7 < -130 && n19 < -110);
    assert(m.resets == 0);
}

int main(void)
{
    check(64 * 44100.0, "DSD64");
    check(256 * 44100.0, "DSD256");
    /* full 50% modulation (0 dBFS) stays stable */
    bae_sdm m;
    bae_sdm_init(&m);
    for (long i = 0; i < 2822400; i++) bae_sdm_bit(&m, 0.5 * sin(2 * M_PI * 997 * i / 2822400.0));
    assert(m.resets == 0);
    puts("test_dsd: ok");
    return 0;
}
