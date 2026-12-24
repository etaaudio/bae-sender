/* BAE Player's real-time audio callback. SPDX-License-Identifier: MPL-2.0
 *
 * Input buffer 0 is the tap of the BAE device; output buffer 0 is ETA. Both stereo interleaved
 * float32. On the real-time thread: no allocation, no freeing, no locks, no system calls.
 * Settings changes reach the running build through a sequence-locked mailbox and bae_dsp_set, at
 * the next callback, as the VST applies its parameters every process() call. Builds (a Dsp for
 * one rate) are made only at start and on a rate change: they come in through `pending`, warm up
 * for 50 ms on the same input, crossfade in linearly over 20 ms, and leave through `retired`. While
 * Tone is on and the rate has no build yet it's silent: the dry sound could be far louder than the wet
 * (design: docs/designs/eta-bae.md, "Audio callback"). */
#include "io.h"
#include <mach/mach_time.h>
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

struct bae_build { Dsp *dsp; float fs; uint32_t tail; };   /* tail: how long Convolution sounds on */

struct bae_io {
    uint32_t max;
    float *dl, *dr, *al, *ar, *bl, *br;      /* dry, active wet, warming wet */
    /* owned by the callback */
    bae_build *active, *warming, *to_retire;
    uint32_t warm_left, fade_left, fade_len, silent;
    float g;                                  /* Tone fade, 0 dry .. 1 wet */
    float v;                                  /* 0 while Tone is on with no build for the rate, then up over 20 ms */
    int waiting;                              /* Tone is on and there's no build */
    uint32_t hold;                            /* the new build runs this much longer before it's heard */
    /* shared */
    _Atomic(bae_build *) pending, retired;
    _Atomic uint32_t fs;
    _Atomic int on, faded_out;
    _Atomic uint64_t buffers, sum_ns, max_ns, period_ns;
    _Atomic uint32_t guard_bits, in_bits;     /* floats, as bits */
    _Atomic uint32_t sseq;                    /* settings mailbox: odd while the main thread writes */
    bae_settings sbox;
    uint32_t applied;                         /* callback: the last sseq it applied */
    _Atomic uint32_t taken, rejected, unbuilt; /* settings the callback took; the DSP refused; arrived with no build */
    mach_timebase_info_data_t tb;
};

static void store_max_f(_Atomic uint32_t *slot, float v)
{
    uint32_t old = atomic_load_explicit(slot, memory_order_relaxed), nv;
    memcpy(&nv, &v, sizeof nv);
    for (;;) {
        float o; memcpy(&o, &old, sizeof o);
        if (v <= o || atomic_compare_exchange_weak_explicit(slot, &old, nv, memory_order_relaxed, memory_order_relaxed)) return;
    }
}

bae_io *bae_io_create(uint32_t max_frames)
{
    if (!max_frames) max_frames = 4096;
    bae_io *io = calloc(1, sizeof *io);
    float *mem = calloc((size_t)max_frames * 6, sizeof(float));
    if (!io || !mem) { free(io); free(mem); return NULL; }
    io->max = max_frames;
    io->dl = mem; io->dr = mem + max_frames; io->al = mem + 2 * max_frames;
    io->ar = mem + 3 * max_frames; io->bl = mem + 4 * max_frames; io->br = mem + 5 * max_frames;
    atomic_store(&io->on, 1);   /* v is 0: silent until the first build, or Tone off */
    atomic_store(&io->fs, 48000);
    mach_timebase_info(&io->tb);
    return io;
}

void bae_build_free(bae_build *b)
{
    if (!b) return;
    bae_dsp_free(b->dsp);
    free(b);
}

void bae_io_destroy(bae_io *io)
{
    if (!io) return;
    bae_build_free(io->active);
    bae_build_free(io->warming);
    bae_build_free(io->to_retire);
    bae_build_free(atomic_exchange(&io->pending, NULL));
    bae_build_free(atomic_exchange(&io->retired, NULL));
    free(io->dl);
    free(io);
}

bae_build *bae_build_new(float fs, const bae_settings *s, const bae_ir *ir)
{
    Dsp *d = bae_dsp_new_ir(fs, s, ir);
    if (!d) return NULL;
    bae_build *b = malloc(sizeof *b);
    if (!b) { bae_dsp_free(d); return NULL; }
    *b = (bae_build){ d, fs, bae_dsp_tail(d) };
    return b;
}

bae_build *bae_io_publish(bae_io *io, bae_build *b) { return atomic_exchange(&io->pending, b); }
bae_build *bae_io_take_retired(bae_io *io) { return atomic_exchange(&io->retired, NULL); }
void bae_io_set_rate(bae_io *io, uint32_t fs) { atomic_store(&io->fs, fs); }
void bae_io_set_settings(bae_io *io, const bae_settings *s)
{
    uint32_t q = atomic_load_explicit(&io->sseq, memory_order_relaxed);
    atomic_store_explicit(&io->sseq, q + 1, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    memcpy(&io->sbox, s, sizeof *s);
    atomic_store_explicit(&io->sseq, q + 2, memory_order_release);
}

/* Callback: applies new settings if a whole copy can be read; otherwise tries again next time. */
static void take_settings(bae_io *io, uint32_t fs)
{
    uint32_t q1 = atomic_load_explicit(&io->sseq, memory_order_acquire);
    if (q1 == io->applied || (q1 & 1)) return;
    bae_settings s;
    memcpy(&s, &io->sbox, sizeof s);
    atomic_thread_fence(memory_order_acquire);
    if (atomic_load_explicit(&io->sseq, memory_order_relaxed) != q1) return;
    io->applied = q1;
    atomic_fetch_add_explicit(&io->taken, 1, memory_order_relaxed);
    if (!io->active && !io->warming) atomic_fetch_add_explicit(&io->unbuilt, 1, memory_order_relaxed);
    if (io->active && bae_dsp_set(io->active->dsp, (float)fs, &s)) atomic_fetch_add_explicit(&io->rejected, 1, memory_order_relaxed);
    if (io->warming && bae_dsp_set(io->warming->dsp, (float)fs, &s)) atomic_fetch_add_explicit(&io->rejected, 1, memory_order_relaxed);
}

void bae_io_settings_counts(const bae_io *io, uint32_t out[3])
{
    out[0] = atomic_load(&io->taken); out[1] = atomic_load(&io->rejected); out[2] = atomic_load(&io->unbuilt);
}

void bae_io_set_on(bae_io *io, int on) { atomic_store(&io->on, on != 0); atomic_store(&io->faded_out, 0); }
uint32_t bae_io_active_os(const bae_io *io) { return io->active ? bae_dsp_os(io->active->dsp) : 99; }
int  bae_io_faded_out(const bae_io *io) { return atomic_load(&io->faded_out); }

void bae_io_read_stats(bae_io *io, bae_io_stats *out, int reset_max)
{
    uint64_t n = atomic_load(&io->buffers), sum = atomic_load(&io->sum_ns);
    float gd, inp;
    uint32_t gb = reset_max ? atomic_exchange(&io->guard_bits, 0) : atomic_load(&io->guard_bits);
    uint32_t ib = reset_max ? atomic_exchange(&io->in_bits, 0) : atomic_load(&io->in_bits);
    memcpy(&gd, &gb, sizeof gd); memcpy(&inp, &ib, sizeof inp);
    *out = (bae_io_stats){ n, n ? (double)sum / (double)n : 0, (double)(reset_max ? atomic_exchange(&io->max_ns, 0) : atomic_load(&io->max_ns)),
                           (double)atomic_load(&io->period_ns), gd, inp };
}

static void flush_denormals(void)
{
#if defined(__aarch64__)
    uint64_t fpcr;
    __asm__ volatile("mrs %0, fpcr" : "=r"(fpcr));
    if (!(fpcr & (1ull << 24))) __asm__ volatile("msr fpcr, %0" : : "r"(fpcr | (1ull << 24)));
#endif
}

/* Hands a finished build to the main thread; if the slot is full, tries again next callback. */
static void retire(bae_io *io)
{
    if (!io->to_retire) return;
    bae_build *expect = NULL;
    if (atomic_compare_exchange_strong(&io->retired, &expect, io->to_retire)) io->to_retire = NULL;
}

/* An app can send anything: not-a-number would stay in the effects' filters for good, and a wild value is as loud.
 * +18 dBFS is more than any app means to send. */
static float sane(float x) { return x >= -8.0f && x <= 8.0f ? x : x > 8.0f ? 8.0f : x < -8.0f ? -8.0f : 0.0f; }

static void chunk(bae_io *io, const float *in, float *out, uint32_t n, uint32_t fs)
{
    float peak = 0;
    for (uint32_t i = 0; i < n; i++) {
        io->dl[i] = sane(in[2 * i]); io->dr[i] = sane(in[2 * i + 1]);
        peak = fmaxf(peak, fmaxf(fabsf(io->dl[i]), fabsf(io->dr[i])));
    }
    store_max_f(&io->in_bits, peak);

    if (io->active) {
        memcpy(io->al, io->dl, n * sizeof(float)); memcpy(io->ar, io->dr, n * sizeof(float));
        bae_dsp_process(io->active->dsp, io->al, io->ar, n);
    }
    if (io->warming) {
        memcpy(io->bl, io->dl, n * sizeof(float)); memcpy(io->br, io->dr, n * sizeof(float));
        bae_dsp_process(io->warming->dsp, io->bl, io->br, n);
        if (io->warm_left) {
            io->warm_left = io->warm_left > n ? io->warm_left - n : 0;   /* output discarded */
            if (!io->warm_left) io->fade_left = io->fade_len;
        } else {
            for (uint32_t i = 0; i < n; i++) {   /* linear: the two are correlated */
                float w = io->fade_left ? 1.0f - (float)io->fade_left / (float)io->fade_len : 1.0f;   /* past the fade: the new build */
                io->al[i] += w * (io->bl[i] - io->al[i]);
                io->ar[i] += w * (io->br[i] - io->ar[i]);
                if (io->fade_left) io->fade_left--;
            }
            if (!io->fade_left) {
                io->to_retire = io->active;
                io->active = io->warming;
                io->warming = NULL;
            }
        }
    }

    /* Tone on/off: out = dry + g (wet - dry), g linear over 20 ms. */
    float target = atomic_load_explicit(&io->on, memory_order_relaxed) && io->active ? 1.0f : 0.0f;
    float step = 1.0f / (0.02f * (float)fs);
    int silent_in = peak == 0.0f;
    io->silent = !silent_in ? 0 : io->silent < 1u << 30 ? io->silent + n : io->silent;
    int zeros = io->silent >= fs / 2 + (io->active ? io->active->tail : 0);   /* 0.5 s of exact silence in: exact silence out. The effects' tails are over by then (safety.rs), Convolution's after its own */
    for (uint32_t i = 0; i < n; i++) {
        io->g += io->g < target ? fminf(step, target - io->g) : -fminf(step, io->g - target);
        float l = io->dl[i], r = io->dr[i];
        if (io->active && io->g >= 1.0f) { l = io->al[i]; r = io->ar[i]; }   /* exactly the DSP's output */
        else if (io->active && io->g > 0) { l += io->g * (io->al[i] - l); r += io->g * (io->ar[i] - r); }
        if (io->hold) io->hold--;
        else if (io->waiting) io->v = fmaxf(0, io->v - step);
        else if (io->v < 1) io->v = fminf(1, io->v + step);
        out[2 * i] = zeros ? 0.0f : io->v * l;
        out[2 * i + 1] = zeros ? 0.0f : io->v * r;
    }
}

OSStatus bae_io_proc(AudioObjectID dev, const AudioTimeStamp *now, const AudioBufferList *in, const AudioTimeStamp *in_time,
                     AudioBufferList *out, const AudioTimeStamp *out_time, void *ctx)
{
    (void)dev; (void)now; (void)in_time; (void)out_time;
    bae_io *io = ctx;
    uint64_t t0 = mach_absolute_time();
    flush_denormals();
    if (!out || !out->mNumberBuffers || !out->mBuffers[0].mData) return noErr;
    float *dst = out->mBuffers[0].mData;
    uint32_t out_frames = out->mBuffers[0].mDataByteSize / 8;
    if (!in || !in->mNumberBuffers || !in->mBuffers[0].mData || out->mBuffers[0].mNumberChannels != 2) {
        memset(dst, 0, out->mBuffers[0].mDataByteSize);
        return noErr;
    }
    const float *src = in->mBuffers[0].mData;
    uint32_t frames = in->mBuffers[0].mDataByteSize / 8;
    if (frames > out_frames) frames = out_frames;
    uint32_t fs = atomic_load_explicit(&io->fs, memory_order_relaxed);
    int on = atomic_load_explicit(&io->on, memory_order_relaxed);

    /* A build for another rate is never used: drop it. */
    if (io->active && io->active->fs != (float)fs && !io->to_retire) {
        io->to_retire = io->active; io->active = NULL;
        if (io->g > 0) io->v = 0;   /* the cut itself: source_bae.c smooths it */
    }
    if (io->warming && io->warming->fs != (float)fs && !io->to_retire) { io->to_retire = io->warming; io->warming = NULL; }
    retire(io);
    if (!io->warming && !io->to_retire) {
        bae_build *p = atomic_exchange_explicit(&io->pending, NULL, memory_order_acquire);
        if (p && p->fs != (float)fs) io->to_retire = p;
        else if (p && !io->active) {   /* from dry: the Tone fade brings it in; from silence: warmed up, then up over 20 ms */
            io->active = p;
            if (io->v == 0) { io->hold = on ? fs / 20 : 0; io->g = on ? 1.0f : 0.0f; }
        }
        else if (p) { io->warming = p; io->warm_left = fs / 20; io->fade_len = fs / 50; io->fade_left = 0; }
    }

    io->waiting = on && !io->active;

    take_settings(io, fs);
    for (uint32_t done = 0; done < frames;) {
        uint32_t n = frames - done < io->max ? frames - done : io->max;
        chunk(io, src + 2 * done, dst + 2 * done, n, fs);
        done += n;
    }
    if (out_frames > frames) memset(dst + 2 * frames, 0, (size_t)(out_frames - frames) * 8);
    retire(io);
    atomic_store_explicit(&io->faded_out, io->g == 0.0f && !atomic_load_explicit(&io->on, memory_order_relaxed), memory_order_relaxed);

    if (io->active) store_max_f(&io->guard_bits, bae_dsp_guard_db(io->active->dsp));
    uint64_t ns = (mach_absolute_time() - t0) * io->tb.numer / io->tb.denom;
    atomic_fetch_add_explicit(&io->buffers, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&io->sum_ns, ns, memory_order_relaxed);
    if (ns > atomic_load_explicit(&io->max_ns, memory_order_relaxed)) atomic_store_explicit(&io->max_ns, ns, memory_order_relaxed);
    if (fs) atomic_store_explicit(&io->period_ns, (uint64_t)frames * 1000000000ull / fs, memory_order_relaxed);
    return noErr;
}

AudioDeviceIOProc bae_io_proc_ptr(void) { return bae_io_proc; }

/* ---- main-thread helpers ---- */

void bae_settings_set_name(bae_settings *s, const char *utf8)
{
    memset(s->name, 0, sizeof s->name);
    if (!utf8) return;
    size_t n = strlen(utf8);
    if (n >= sizeof s->name) {   /* cut on a UTF-8 character boundary */
        n = sizeof s->name - 1;
        while (n && ((unsigned char)utf8[n] & 0xC0) == 0x80) n--;
    }
    memcpy(s->name, utf8, n);
}

void bae_settings_get_name(const bae_settings *s, char *out, size_t len)
{
    if (!len) return;
    size_t n = strnlen(s->name, sizeof s->name);
    if (n >= len) n = len - 1;
    memcpy(out, s->name, n);
    out[n] = 0;
}

void bae_harmonics_percent(const bae_settings *s, float out[5])
{
    for (int k = 0; k < 5; k++) out[k] = 0;
    if (!s || s->harm_kind == BAE_HARM_OFF) return;
    bae_settings h = *s;
    h.bmode = 0; h.feed = BAE_FEED_OFF; h.guard = 0; h.sat_on = 0;   /* Harmonics alone */
    enum { FS = 48000, N = 9600, SKIP = 2400 };
    Dsp *d = bae_dsp_new(FS, &h);
    if (!d) return;
    float *l = malloc(N * sizeof(float)), *r = malloc(N * sizeof(float));
    if (!l || !r) { free(l); free(r); bae_dsp_free(d); return; }
    for (int i = 0; i < N; i++) l[i] = r[i] = 1.0f * sinf(2.0f * (float)M_PI * 1000.0f * (float)i / FS);
    bae_dsp_process(d, l, r, N);
    bae_dsp_free(d);
    double amp[6];
    for (int k = 1; k <= 6; k++) {   /* single DFT bins at k kHz, Hann window */
        double re = 0, im = 0, m = N - SKIP;
        for (int i = SKIP; i < N; i++) {
            double w = 0.5 - 0.5 * cos(2 * M_PI * (i - SKIP) / m), ph = 2 * M_PI * 1000.0 * k * i / FS;
            re += l[i] * w * cos(ph); im += l[i] * w * sin(ph);
        }
        amp[k - 1] = sqrt(re * re + im * im);
    }
    free(l); free(r);
    for (int k = 0; k < 5; k++) out[k] = amp[0] > 0 ? (float)(100.0 * amp[k + 1] / amp[0]) : 0;
}
