/* Convolution while music plays, as baed does it: a response loaded, swapped for another, taken away, switched on and off, and
 * every setting of it changed, at several rates. No jump, no thump, no DC and nothing over full scale, with responses made to
 * cause them. After the music a reverb rings out instead of being cut. With "table": prints the worst of each.
 * SPDX-License-Identifier: MPL-2.0 */
#include "io.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 0 one sample, 1 a second of reverb, 2 lopsided: DC and bass 40 dB up, 3 much too loud, 4 turned over */
static bae_ir *make(int kind, uint32_t rate)
{
    uint32_t n = kind == 1 ? rate : kind == 0 ? 1 : kind == 2 ? rate / 4 : 200, bytes = n * 4;
    uint8_t *w = calloc(1, 44 + bytes);
    float *x = (float *)(void *)(w + 44);
    memcpy(w, "RIFF    WAVEfmt \x10\0\0\0\x03\0\x01\0", 24); memcpy(w + 24, &rate, 4); w[32] = 4; w[34] = 32; memcpy(w + 36, "data", 4); memcpy(w + 40, &bytes, 4);
    uint32_t seed = 1;
    for (uint32_t i = 0; i < n; i++) {
        seed = seed * 1664525 + 1013904223;
        float noise = (float)(int32_t)seed / 2147483648.0f;
        x[i] = kind == 0 ? 1 : kind == 1 ? 0.05f * noise * expf(-6.0f * (float)i / (float)n) : kind == 2 ? 0.02f * expf(-8.0f * (float)i / (float)n) : kind == 3 ? 900 * noise : i ? 0 : -1;
    }
    char err[200] = "";
    bae_ir *ir = bae_ir_parse(w, 44 + bytes, err, sizeof err);
    if (!ir) puts(err);
    free(w);
    return ir;
}

int main(int argc, char **argv)
{
    (void)argv;
    static const uint32_t rates[] = { 44100, 96000, 384000, 1536000 };
    int bad = 0;
    for (size_t r = 0; r < sizeof rates / sizeof *rates; r++) {
        uint32_t fs = rates[r], B = fs / 500;
        float *in = calloc(B, 8), *out = calloc(B, 8);
        bae_io *io = bae_io_create(B);
        bae_io_set_rate(io, fs);
        bae_settings s, built;
        bae_settings_default(&s);
        s.conv_norm = 0; built = s;
        bae_ir *ir[] = { make(0, 48000), make(1, 48000), make(2, 44100), make(3, 96000), make(4, 48000), NULL };
        int now = 5, had = -1;
        double last = 0, a = 0, b = 0, own = 0, step = 0, low = 0, peak = 0, dc = 0, k = 2 * M_PI * 5 / fs;
        uint64_t n = 0;
        static const char *what[] = { "start", "on, no file", "file loaded", "reverb", "dc file", "loud file", "turned over", "file removed", "reverb again", "off", "on", "normalized", "length", "delay", "mix", "trim", "swap", "gain", "off, on at once" };
        for (int w = 0; w < 19; w++) {
            double was_step = step, was_low = low;
            for (int i = 0; i < 510; i++) {   /* about 1 s each: past the switch, a second of reverb and the limiter letting go */
                if (i == 0) {
                    switch (w) {
                    case 1: s.conv_on = 1; break;
                    case 2: now = 0; break;  case 3: now = 1; break;  case 4: now = 2; break;  case 5: now = 3; break;
                    case 6: now = 4; break;  case 7: now = 5; break;  case 8: now = 1; break;
                    case 9: s.conv_on = 0; break;  case 10: s.conv_on = 1; break;
                    case 11: s.conv_norm = 1; break;  case 12: s.conv_length = 0.1f; break;  case 13: s.conv_delay = 50; break;
                    case 14: s.conv_mix = 0.3f; s.conv_norm = 0; break;  case 15: s.conv_trim = 12; break;
                    case 16: s.conv_channels = 3; break;  case 17: s.gain_db = 6; break;
                    default: break;
                    }
                }
                if (w == 18 && i < 40) s.conv_on = i / 5 % 2;   /* faster than a build comes in */
                if (i == 0 || w == 18) bae_io_set_settings(io, &s);
                if (i < 41 && (had == -1 || bae_needs_build(&built, &s) || (s.conv_on && had != now))) {
                    bae_build_free(bae_io_publish(io, bae_build_new((float)fs, &s, ir[now])));
                    built = s; had = now;
                }
                for (uint32_t j = 0; j < B; j++, n++)
                    in[2 * j] = in[2 * j + 1] = (float)(0.4 * sin(2 * M_PI * 50 * (double)n / fs) + 0.2 * sin(2 * M_PI * 1000 * (double)n / fs));
                AudioBufferList il = { 1, { { 2, B * 8, in } } }, ol = { 1, { { 2, B * 8, out } } };
                bae_io_proc(0, NULL, &il, NULL, &ol, NULL, io);
                bae_build_free(bae_io_take_retired(io));
                static double sum;
                static uint32_t left;
                if (i == 405) { sum = 0; left = fs / 5; }   /* 0.2 s: whole waves */
                for (uint32_t j = 0; j < B; j++) {
                    double x = out[2 * j], d = fabs(x - last);
                    last = x;
                    if (left) { sum += x; if (!--left) { double m = fabs(sum / (fs / 5)); if (argc > 1 && m > 1e-4) printf("%8u %-16s DC %.1f\n", fs, what[w], 20 * log10(m)); dc = fmax(dc, m); } }
                    a += (x - a) * k; b += (a - b) * k;
                    peak = fmax(peak, fabs(x));
                    if (w) { step = fmax(step, d); low = fmax(low, fabs(b)); }
                }
            }
            if (argc > 1 && (step > was_step || low > was_low)) printf("%8u %-16s step %.4f, below 5 Hz %.1f dBFS\n", fs, what[w], step, 20 * log10(low));
        }
        own = 2 * M_PI * (1000.0 / fs) * 1.0;   /* a full-scale 1 kHz tone's own: the loud ones end at the limiter */
        /* silence: a one-second reverb rings out, nothing is cut, and then it's exact silence */
        s.conv_on = 1; s.conv_mix = 1; s.conv_length = 1; s.conv_delay = 0; s.conv_trim = 0; s.gain_db = 0;
        bae_build_free(bae_io_publish(io, bae_build_new((float)fs, &s, ir[1])));
        double at[8] = { 0 };
        for (int i = 0; i < 2000; i++) {   /* 1 s of music, 3 s of none */
            for (uint32_t j = 0; j < B; j++, n++) in[2 * j] = in[2 * j + 1] = i < 500 ? (float)(0.5 * sin(2 * M_PI * 440 * (double)n / fs)) : 0;
            AudioBufferList il = { 1, { { 2, B * 8, in } } }, ol = { 1, { { 2, B * 8, out } } };
            bae_io_proc(0, NULL, &il, NULL, &ol, NULL, io);
            bae_build_free(bae_io_take_retired(io));
            for (uint32_t j = 0; j < 2 * B; j++) at[i / 250] = fmax(at[i / 250], fabsf(out[j]));
        }
        int over = step > 1.5 * own || 20 * log10(low) > -20 || peak > 1.0001 || 20 * log10(dc + 1e-9) > -55 || !(at[4] > 1e-5) || at[7] != 0;
        bad += over;
        if (argc > 1 || over)
            printf("%8u worst step %.4f (a full-scale 1 kHz tone's own %.4f); below 5 Hz %.1f dBFS; DC %.1f; peak %.3f; reverb after 0.5 s %.0f dBFS, after 2 s %s%s\n",
                   fs, step, own, 20 * log10(low), 20 * log10(dc + 1e-9), peak, 20 * log10(at[4] + 1e-9), at[7] == 0 ? "silent" : "NOT silent", over ? "  OVER" : "");
        bae_io_destroy(io);
        for (int i = 0; i < 5; i++) bae_ir_free(ir[i]);
        free(in); free(out);
    }
    assert(!bad);
    puts("test_conv: ok");
    return 0;
}
