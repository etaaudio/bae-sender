/* Checks for app/io.c, the real-time callback. SPDX-License-Identifier: MPL-2.0
 * Run: make check (address and undefined-behaviour sanitizers). */
#include "io.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

enum { FS = 48000, B = 256 };

/* Runs `frames` of interleaved stereo through the callback in 256-frame buffers. */
static void run(bae_io *io, const float *in, float *out, int frames)
{
    for (int done = 0; done < frames; done += B) {
        UInt32 n = (UInt32)(frames - done < B ? frames - done : B);
        AudioBufferList i = { 1, { { 2, n * 8, (void *)(in + 2 * done) } } }, o = { 1, { { 2, n * 8, out + 2 * done } } };
        bae_io_proc(0, NULL, &i, NULL, &o, NULL, io);
    }
}

static void sine(float *x, int frames, float hz, float amp)
{
    for (int i = 0; i < frames; i++) x[2 * i] = x[2 * i + 1] = amp * sinf(2 * (float)M_PI * hz * (float)i / FS);
}

static float rms(const float *x, int from, int to)
{
    double s = 0;
    for (int i = from; i < to; i++) s += (double)x[2 * i] * x[2 * i];
    return (float)sqrt(s / (to - from));
}

static float in[2 * FS], out[2 * FS], ref[2 * FS];

int main(void)
{
    bae_settings s;
    bae_settings_default(&s);
    char msg[256];
    assert(bae_preset_parse("#v=1&n=Default&xf=light&bm=40&bdb=6", &s, msg, sizeof msg) == 0);

    /* 1. Tone on, no build yet (the service just started): silent, as the plain sound can be far louder than the effects'.
     * Then up from silence, never above the effects' own level. Tone off: the plain sound, no build needed. */
    bae_settings q = s;
    q.gain_db = -20; q.bmode = 0; q.feed = BAE_FEED_OFF;
    bae_io *io = bae_io_create(1024);
    sine(in, FS / 4, 1000, 0.5f);
    run(io, in, out, FS / 4);
    for (int i = 0; i < FS / 2; i++) assert(out[i] == 0);
    assert(bae_io_publish(io, bae_build_new(FS, &q, NULL)) == NULL);
    run(io, in, out, FS / 4);
    for (int i = 0; i < FS / 2; i++) assert(fabsf(out[i]) < 0.055f);
    assert(rms(out, FS / 8, FS / 4) > 0.03f);
    bae_io_destroy(io);
    io = bae_io_create(1024);
    bae_io_set_on(io, 0);
    run(io, in, out, FS / 4);
    for (int i = FS / 50 + B; i < FS / 4; i++) assert(out[2 * i] == in[2 * i]);
    bae_io *off = bae_io_create(1024);   /* Tone off and a build at once: only the 20 ms fade-in */
    bae_io_set_on(off, 0);
    assert(bae_io_publish(off, bae_build_new(FS, &q, NULL)) == NULL);
    run(off, in, out, FS / 4);
    for (int i = FS / 50 + 1; i < FS / 4; i++) assert(out[2 * i] == in[2 * i]);
    bae_io_destroy(off);
    bae_io_set_on(io, 1);   /* on, still no build: fades to silence */
    run(io, in, out, FS / 4);
    for (int i = 1; i < FS / 4; i++) assert(fabsf(out[2 * i] - out[2 * i - 2]) < 0.07f);
    for (int i = FS / 50 + B; i < FS / 4; i++) assert(out[2 * i] == 0);

    /* 2. With a build, after the 50 ms warm-up and the 20 ms fade-in: exactly what the DSP outputs on its own. */
    bae_build *b = bae_build_new(FS, &s, NULL);
    assert(b && bae_io_publish(io, b) == NULL);
    run(io, in, out, FS / 4);
    Dsp *d = bae_dsp_new(FS, &s);
    static float l[FS], r[FS];
    for (int i = 0; i < FS / 4; i++) { l[i] = in[2 * i]; r[i] = in[2 * i + 1]; }
    bae_dsp_process(d, l, r, FS / 4);
    bae_dsp_free(d);
    for (int i = FS / 20 + FS / 50 + B; i < FS / 4; i++) assert(out[2 * i] == l[i] && out[2 * i + 1] == r[i]);

    /* 3. A new build with the same settings: warm-up then linear crossfade; a 1 kHz sine keeps its level. */
    sine(in, FS, 1000, 0.5f);
    run(io, in, ref, FS / 4);                       /* steady state, before the swap */
    float before = rms(ref, FS / 8, FS / 4);
    assert(bae_io_publish(io, bae_build_new(FS, &s, NULL)) == NULL);
    run(io, in, out, FS / 4);
    for (int w = 0; w + 240 <= FS / 4; w += 240)   /* every 5 ms window through warm-up and fade */
        assert(fabsf(20 * log10f(rms(out, w, w + 240) / before)) < 0.1f);
    bae_build *old = bae_io_take_retired(io);
    assert(old);                                    /* the replaced build came back to be freed */
    bae_build_free(old);

    /* 4. A build for the wrong rate is never used: it comes straight back. */
    assert(bae_io_publish(io, bae_build_new(44100, &s, NULL)) == NULL);
    run(io, in, out, B);
    old = bae_io_take_retired(io);
    assert(old);
    bae_build_free(old);

    /* 5. Exact silence in gives exact silence out within 0.5 s, effects' tails and all. */
    static float silence[2 * FS];
    run(io, in, out, FS / 4);
    run(io, silence, out, FS);
    for (int i = FS / 2 + B; i < FS; i++) assert(out[2 * i] == 0.0f && out[2 * i + 1] == 0.0f);

    /* 6. Tone off: fades to dry within 20 ms, then output equals input; faded_out reports it. */
    bae_io_set_on(io, 0);
    run(io, in, out, FS / 10);
    assert(bae_io_faded_out(io));
    for (int i = FS / 50 + B; i < FS / 10; i++) assert(out[2 * i] == in[2 * i]);

    /* 7. A rate change drops the active build at once: silent until a build for the new rate arrives. */
    bae_io_set_on(io, 1);
    bae_io_set_rate(io, 96000);
    run(io, in, out, B);
    run(io, in, out, FS / 10);
    for (int i = FS / 25 + B; i < FS / 10; i++) assert(out[2 * i] == 0);   /* 20 ms at 96 kHz */
    old = bae_io_take_retired(io);
    assert(old);
    bae_build_free(old);

    /* 8. Peak guard: full-scale 40 Hz with B-Mode +12 dB at 40 Hz stays at or below -0.3 dBFS. */
    bae_io_set_rate(io, FS);
    assert(bae_preset_parse("#v=1&n=Loud&bm=40&bdb=12", &s, msg, sizeof msg) == 0);
    assert(bae_io_publish(io, bae_build_new(FS, &s, NULL)) == NULL);
    sine(in, FS, 40, 1.0f);
    run(io, in, out, FS);
    float peak = 0;
    for (int i = FS / 10; i < FS; i++) peak = fmaxf(peak, fabsf(out[2 * i]));
    assert(20 * log10f(peak) <= -0.3f + 0.01f);

    /* 10. Settings through the mailbox: no new build; after the glides, the same as a fresh build. */
    bae_settings s2;
    assert(bae_preset_parse("#v=1&n=Two&tube=300b&td=3&xf=strong&bm=20", &s2, msg, sizeof msg) == 0);
    bae_io_set_settings(io, &s2);
    sine(in, FS, 1000, 0.5f);
    run(io, in, out, FS);
    assert(bae_io_take_retired(io) == NULL);        /* nothing was rebuilt */
    d = bae_dsp_new(FS, &s2);
    static float l3[FS], r3[FS];
    for (int i = 0; i < FS; i++) { l3[i] = in[2 * i]; r3[i] = in[2 * i + 1]; }
    bae_dsp_process(d, l3, r3, FS);
    bae_dsp_free(d);
    for (int i = FS - 4800; i < FS; i++) assert(fabsf(out[2 * i] - l3[i]) < 1e-3f);

    /* 9. Harmonics helper: a 300B adds mostly 2nd harmonic. */
    float h[5];
    assert(bae_preset_parse("#v=1&n=T&tube=300b", &s, msg, sizeof msg) == 0);
    bae_harmonics_percent(&s, h);
    assert(h[0] > h[1] && h[0] > 0.1f);

    /* 11. Bad input (not-a-number, infinity, absurd levels) never comes out, and the sound after it is as before. */
    sine(in, FS, 1000, 0.5f);
    for (int on = 0; on < 2; on++) {
        bae_io_set_on(io, on);
        run(io, in, out, FS / 4);
        run(io, in, ref, FS / 4);
        static float bad[2 * B];
        for (int i = 0; i < 2 * B; i++) bad[i] = i % 4 == 0 ? NAN : i % 4 == 1 ? INFINITY : i % 4 == 2 ? -1e30f : 0.1f;
        run(io, bad, out, B);
        for (int i = 0; i < 2 * B; i++) assert(fabsf(out[i]) <= (on ? 1.0f : 8.0f));
        run(io, in, out, FS); run(io, in, out, FS); run(io, in, out, FS);
        run(io, in, out, FS / 4);
        for (int i = 0; i < FS / 2; i++) assert(fabsf(out[i] - ref[i]) < 1e-3f);
    }

    bae_io_destroy(io);
    puts("test_io: ok");
    return 0;
}
