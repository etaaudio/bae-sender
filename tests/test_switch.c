/* Changing the oversampling, the stages' order or mid/side while music plays, as baed does it (settings to the running build, then a new build):
 * every setting to every other, every style and the peak guard alone, several rates and moments in the wave.
 * No jump and no thump. With "table": prints the worst of each. SPDX-License-Identifier: MPL-2.0 */
#include "io.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bae_io *io;
static bae_settings s;
static bae_settings built;

static void apply(uint32_t fs)
{
    bae_io_set_settings(io, &s);
    if (!bae_needs_build(&built, &s)) return;
    bae_build_free(bae_io_publish(io, bae_build_new((float)fs, &s, NULL)));
    built = s;
}

enum { SAT = 9 };   /* the Saturator with one shape in every band */

int main(int argc, char **argv)
{
    (void)argv;
    static const struct { const char *name; int kind, index; float gain; } style[] = {
        { "300B", BAE_HARM_TUBE, 0, 0 }, { "845", BAE_HARM_TUBE, 1, 0 }, { "6SN7", BAE_HARM_TUBE, 2, 0 }, { "12AU7", BAE_HARM_TUBE, 3, 0 },
        { "Tape", BAE_HARM_TUBE, 4, 0 }, { "Vinyl", BAE_HARM_TUBE, 5, 0 },
        { "Soft", SAT, 1, 0 }, { "Hard", SAT, 2, 0 }, { "Asymmetric", SAT, 3, 0 }, { "Gentle", SAT, 4, 0 }, { "845 bands", SAT, 6, 0 },
        { "guard only", BAE_HARM_OFF, 0, 6 },
    };
    static const uint32_t rates[] = { 44100, 48000, 96000, 192000, 768000 };
    int bad = 0;
    for (size_t r = 0; r < sizeof rates / sizeof *rates; r++) {
        for (size_t m = 0; m < sizeof style / sizeof *style; m++) {
            uint32_t fs = rates[r], B = fs / 500, blocks = 150;   /* 2 ms blocks, 0.3 s a setting */
            float *in = malloc(B * 8), *out = malloc(B * 8);
            io = bae_io_create(B);
            bae_io_set_rate(io, fs);
            bae_settings_default(&s);
            s.sat_on = style[m].kind == SAT;
            if (s.sat_on) for (int i = 0; i < 3; i++) { s.band_shape[i] = (uint8_t)style[m].index; s.band_drive[i] = 12; }
            else { s.harm_kind = (uint8_t)style[m].kind; s.harm_index = (uint8_t)style[m].index; s.drive_db = 12; }
            s.gain_db = style[m].gain;
            built = s; built.os = 99; s.os = 0;
            apply(fs);
            double own = 0, step = 0, low = 0, own_low = 0, a = 0, b = 0, last = 0, k = 2 * M_PI * 5 / fs;
            uint64_t n = 0;
            /* every ordered pair of 5 settings, one after another, each at another moment of the wave */
            static const uint8_t walk[] = { 0, 1, 0, 2, 0, 3, 0, 4, 1, 2, 1, 3, 1, 4, 2, 3, 2, 4, 3, 4, 0 };
            for (size_t w = 0; w < sizeof walk; w++) {
                for (uint32_t i = 0; i < blocks + w % 5; i++) {
                    if (i == 0) { 
                        s.os = walk[w]; s.mix = w % 2 ? 0.9f : 1;
                        if (w % 3 == 1) { uint8_t o = s.order[0]; memmove(s.order, s.order + 1, 6); s.order[6] = o; }   /* the first stage goes last */
                        if (w % 4 == 2) s.sat_through = (uint8_t)((s.sat_through + 1) % 3);
                        apply(fs);
                    }   /* another setting at the same moment */
                    for (uint32_t j = 0; j < B; j++, n++)
                        in[2 * j] = in[2 * j + 1] = (float)(0.5 * sin(2 * M_PI * 50 * (double)n / fs) + 0.3 * sin(2 * M_PI * 1000 * (double)n / fs));
                    AudioBufferList il = { 1, { { 2, B * 8, in } } }, ol = { 1, { { 2, B * 8, out } } };
                    bae_io_proc(0, NULL, &il, NULL, &ol, NULL, io);
                    bae_build_free(bae_io_take_retired(io));
                    for (uint32_t j = 0; j < B; j++) {
                        double x = out[2 * j], d = fabs(x - last);
                        last = x;
                        a += (x - a) * k; b += (a - b) * k;
                        if (w == 0) continue;   /* the start */
                        if (i > 75 && i < 145) { own = fmax(own, d); own_low = fmax(own_low, fabs(b)); }   /* settled */
                        else { step = fmax(step, d); low = fmax(low, fabs(b)); }
                    }
                }
            }
            assert(bae_io_active_os(io) == bae_os_used(fs, 0));
            int over = step > 1.6 * own || 20 * log10(low) > -20;
            bad += over;
            if (argc > 1 || over)
                printf("%6u %-10s step %.3f, the sound's own %.3f; below 5 Hz %.1f dBFS, the sound's own %.1f%s\n",
                       fs, style[m].name, step, own, 20 * log10(low), 20 * log10(own_low), over ? "  OVER" : "");
            bae_io_destroy(io);
            free(in); free(out);
        }
    }
    assert(!bad);
    /* The cap: 16x only where it can be worked out twice over in time. */
    assert(bae_os_used(48000, 4) == 4 && bae_os_used(96000, 4) == 4 && bae_os_used(192000, 4) == 3 && bae_os_used(384000, 4) == 2 && bae_os_used(768000, 4) == 0);
    assert(bae_os_used(1536000, 4) == 0 && bae_os_used(1536000, 255) == 0 && bae_os_used(48000, 255) == 3);
    puts("test_switch: ok");
    return 0;
}
